/*
 *  - Phase 1:
 *      * Per-VM config files: run with multiple VMs via -v <config_vmX>
 *      * Config keys:
 *          - vm_binary=<path to assembly>
 *          - vm_exec_slice_in_instructions=<N>   (optional; last one wins)
 *      * Arithmetic & logical ops: ADD, ADDI, SUB, AND, ANDI, OR, ORI, XOR, XORI, SLT, SLTI
 *      * MOV, LI
 *      * Shifts: SLL, SRL
 *      * Multiply/Divide: MUL (dst = low 32), MULT (HI/LO), DIV (HI/LO)
 *      * DUMP_PROCESSOR_STATE → one register per line: R0=.., R1=.., ... + PC/HI/LO
 *  - Phase 2:
 *      * SNAPSHOT <file> → saves CPU state (binary), resumes after SNAPSHOT when restored
 *      * Start VM from snapshot with -s <snapshot_file> (mixed -v/-s order supported)
 *  - Phase 3:
 *      * Live migration:
 *        - Sender: MIGRATE [IP:PORT]  (sends program text + CPU(pc+1) to receiver, halts locally on success)
 *        - Receiver mode: ./vmm -p <port> (accepts one VM, resumes execution)
 *
 * Usage:
 *   Sender mode:
 *     ./vmm -v config_vm1.txt [-s vm1.snap] -v config_vm2.txt [-s vm2.snap] ...
 *
 *   Receiver mode (for migration):
 *     ./vmm -p 9100
 *
 * Example assembly (sender):
 *   LI r1, 42
 *   MIGRATE [127.0.0.1:9100]
 *   ADDI r2, r1, 1
 *   DUMP_PROCESSOR_STATE
 *
 * Build:
 *   g++ -std=c++17 -O2 -Wall -Wextra -o vmm vmm.cc
 *   (On very old GCC, you might need -lstdc++fs for <filesystem>.)
 */

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <filesystem>
#include <cerrno>
#include <cstring>

#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>

using namespace std;

// --------------------------- Utility ---------------------------
static inline string trim(const string &s){
    size_t i=0,j=s.size();
    while(i<j && isspace((unsigned char)s[i])) ++i;
    while(j>i && isspace((unsigned char)s[j-1])) --j;
    return s.substr(i,j-i);
}

static inline vector<string> splitCommaWS(const string &line){
    vector<string> out; string tok; bool inBrackets=false;
    for(char c: line){
        if(c=='[') inBrackets=true; if(c==']') inBrackets=false;
        if(!inBrackets && (c==',' || isspace((unsigned char)c))){
            if(!tok.empty()){ out.push_back(tok); tok.clear(); }
        } else tok.push_back(c);
    }
    if(!tok.empty()) out.push_back(tok);
    return out;
}

static bool ensureParentDirExists(const std::string& filepath, const std::string& who){
    std::error_code ec;
    std::filesystem::path p(filepath);
    std::filesystem::path dir = p.parent_path();
    if (dir.empty()) return true;
    if (std::filesystem::exists(dir, ec)) return !ec;
    if (std::filesystem::create_directories(dir, ec)) return true;
    std::cerr << "[" << who << "] cannot create directory '" << dir.string()
              << "': " << ec.message() << "\n";
    return false;
}

static bool stripLeadingLabelIfAny(string &line) {
    // label must be at start, before any whitespace, and match [A-Za-z_]\w*:
    size_t colon = line.find(':');
    if (colon == string::npos) return false;

    // ensure no whitespace before colon
    if (line.find_first_of(" \t") != string::npos &&
        line.find_first_of(" \t") < colon) {
        return false;
    }

    // label token must be valid identifier
    string label = line.substr(0, colon);
    if (label.empty()) return false;
    if (!(isalpha((unsigned char)label[0]) || label[0]=='_')) return false;
    for (size_t i=1;i<label.size();++i){
        unsigned char c = (unsigned char)label[i];
        if (!(isalnum(c) || c=='_')) return false;
    }

    // ok: strip label and trim rest
    line = trim(line.substr(colon+1));
    return true;
}


// --------------------------- ISA ---------------------------
enum class Op {
    NOP,
    ADD, ADDI, SUB,
    AND, ANDI, OR, ORI, XOR, XORI,
    SLT, SLTI,
    MOV,
    MUL,       // rd = low 32 bits of (rs * rt), sign-extended to 64
    MULT,      // HI,LO = 64-bit product (signed)
    DIV,       // LO = quotient, HI = remainder (signed)
    SLL, SRL,  // logical shifts on 32-bit value, sa = imm (masked to 5 bits)
    LI,        // LI rt, imm (pseudo)
    DUMP,
    SNAPSHOT,
    MIGRATE
};

struct Instr{
    Op op{Op::NOP};
    int rd{-1}, rs{-1}, rt{-1};
    long long imm{0};
    string sarg; // filename or [ip:port]
    string raw;
};

// --------------------------- CPU/VM State ---------------------------
struct CPU {
    array<int64_t,32> r{};
    uint64_t pc{0};
    int64_t hi{0}, lo{0};
};

struct VM {
    string name;
    vector<Instr> prog;
    vector<string> source_lines;
    CPU cpu;
    bool halted{false};
};

// --------------------------- Parser ---------------------------
static int regIndex(const string &tok){
    string t=tok;
    if(!t.empty() && (t[0]=='$' || t[0]=='r' || t[0]=='R')){
        if(t[0]=='$') t=t.substr(1); else if(t[0]=='r'||t[0]=='R') t=t.substr(1);
    }
    for(char &c: t) c = (char)tolower((unsigned char)c);
    if(t=="zero") return 0;
    try{ int v=stoi(t); if(v>=0 && v<32) return v; }catch(...){ }
    return -1;
}

static Op parseOp(const string &s){
    string t=s; for(char &c: t) c = (char)toupper((unsigned char)c);
    if(t=="ADD") return Op::ADD;
    if(t=="ADDI") return Op::ADDI;
    if(t=="SUB") return Op::SUB;
    if(t=="AND") return Op::AND;
    if(t=="ANDI") return Op::ANDI;
    if(t=="OR") return Op::OR;
    if(t=="ORI") return Op::ORI;
    if(t=="XOR") return Op::XOR;
    if(t=="XORI") return Op::XORI;
    if(t=="SLT") return Op::SLT;
    if(t=="SLTI") return Op::SLTI;
    if(t=="MOV" || t=="MOVE") return Op::MOV;
    if(t=="MUL")  return Op::MUL;
    if(t=="MULT") return Op::MULT;
    if(t=="DIV")  return Op::DIV;
    if(t=="SLL")  return Op::SLL;
    if(t=="SRL")  return Op::SRL;
    if(t=="LI")   return Op::LI;
    if(t=="DUMP_PROCESSOR_STATE" || t=="DUMP") return Op::DUMP;
    if(t=="SNAPSHOT") return Op::SNAPSHOT;
    if(t=="MIGRATE")  return Op::MIGRATE;
    if(t.empty()) return Op::NOP;
    return Op::NOP;
}

// Common parsing switch used by both file and lines parsers
static bool parseOne(const vector<string>& toks, Instr& ins, string vmname, size_t lineno){
    auto needReg=[&](const string &tt){
        int r=regIndex(tt);
        if(r<0){ cerr<<"["<<vmname<<":"<<lineno<<"] Invalid register: "<<tt<<"\n";
                 throw runtime_error("parse error"); }
        return r;
    };

    switch(ins.op){
        case Op::ADD: case Op::SUB: case Op::AND: case Op::OR: case Op::XOR: case Op::SLT: {
            if(toks.size()!=4) throw runtime_error("format: OP rd, rs, rt");
            ins.rd=needReg(toks[1]); ins.rs=needReg(toks[2]); ins.rt=needReg(toks[3]);
            break;
        }
        case Op::ADDI: case Op::ANDI: case Op::ORI: case Op::XORI: case Op::SLTI: {
            if(toks.size()!=4) throw runtime_error("format: OPI rt, rs, imm");
            ins.rt=needReg(toks[1]); ins.rs=needReg(toks[2]); ins.imm=stoll(toks[3]);
            break;
        }
        case Op::MOV: {
            if(toks.size()!=3) throw runtime_error("format: MOV rd, rs");
            ins.rd=needReg(toks[1]); ins.rs=needReg(toks[2]);
            break;
        }
        case Op::MUL: {
            if(toks.size()!=4) throw runtime_error("format: MUL rd, rs, rt");
            ins.rd=needReg(toks[1]); ins.rs=needReg(toks[2]); ins.rt=needReg(toks[3]);
            break;
        }
        case Op::MULT: {
            if(toks.size()!=3) throw runtime_error("format: MULT rs, rt");
            ins.rs=needReg(toks[1]); ins.rt=needReg(toks[2]);
            break;
        }
        case Op::DIV: {
            if(toks.size()!=3) throw runtime_error("format: DIV rs, rt");
            ins.rs=needReg(toks[1]); ins.rt=needReg(toks[2]);
            break;
        }
        case Op::SLL: {
            if(toks.size()!=4) throw runtime_error("format: SLL rd, rs, sa");
            ins.rd=needReg(toks[1]); ins.rs=needReg(toks[2]); ins.imm=stoll(toks[3]);
            break;
        }
        case Op::SRL: {
            if(toks.size()!=4) throw runtime_error("format: SRL rd, rs, sa");
            ins.rd=needReg(toks[1]); ins.rs=needReg(toks[2]); ins.imm=stoll(toks[3]);
            break;
        }
        case Op::LI: {
            if(toks.size()!=3) throw runtime_error("format: LI rt, imm");
            ins.rt=needReg(toks[1]); ins.rs=0; ins.imm=stoll(toks[2]);
            break;
        }
        case Op::DUMP: {
            if(toks.size()!=1) throw runtime_error("format: DUMP_PROCESSOR_STATE");
            break;
        }
        case Op::SNAPSHOT: {
            if(toks.size()!=2) throw runtime_error("format: SNAPSHOT filename");
            ins.sarg=toks[1];
            break;
        }
        case Op::MIGRATE: {
            if(toks.size()!=2) throw runtime_error("format: MIGRATE [ip:port]");
            ins.sarg=toks[1];
            break;
        }
        case Op::NOP: default: {
            cerr << "["<<vmname<<":"<<lineno<<"] Warning: unknown/empty op: '"<<toks[0]<<"' (NOP)\n";
            break;
        }
    }
    return true;
}

static bool parseProgram(const string &path, vector<Instr> &out, string vmname, vector<string>* linesOut){
    ifstream in(path);
    if(!in) { cerr << "["<<vmname<<"] Failed to open "<<path<<"\n"; return false; }
    string line; size_t lineno=0;
    while(getline(in,line)){
        ++lineno;
        string raw=line;
        auto pos=line.find('#'); if(pos!=string::npos) line=line.substr(0,pos);
        line=trim(line); if(line.empty()) continue;
        // auto cpos=line.find(':'); if(cpos!=string::npos){
        //     string rest = trim(line.substr(cpos+1));
        //     if(rest.empty()) continue; else line=rest;
        // }
        stripLeadingLabelIfAny(line);
        if(line.empty()) continue;
        vector<string> toks = splitCommaWS(line);
        if(toks.empty()) continue;
        Instr ins; ins.raw=raw; ins.op = parseOp(toks[0]);
        try{
            parseOne(toks, ins, vmname, lineno);
        }catch(const exception &e){
            cerr << "["<<vmname<<":"<<lineno<<"] Parse error: "<< e.what() << " | line: "<< raw <<"\n";
            return false;
        }
        out.push_back(ins);
        if (linesOut) linesOut->push_back(line);
    }
    return true;
}

static bool parseProgramFromLines(const vector<string>& lines, vector<Instr>& out, string vmname){
    size_t lineno=0;
    for (const string& src : lines){
        ++lineno;
        string line = src;
        line = trim(line);
        if (stripLeadingLabelIfAny(line)) { if (line.empty()) continue; }
        if(line.empty()) continue;
        vector<string> toks = splitCommaWS(line);
        if(toks.empty()) continue;
        Instr ins; ins.raw=line; ins.op = parseOp(toks[0]);
        try{
            parseOne(toks, ins, vmname, lineno);
        }catch(const exception &e){
            cerr << "["<<vmname<<":"<<lineno<<"] Parse error: "<< e.what() << " | line: "<< line <<"\n";
            return false;
        }
        out.push_back(ins);
    }
    return true;
}

// --------------------------- Execution ---------------------------
static void dumpState(const VM &vm){
    cout << "==== DUMP_PROCESSOR_STATE (" << vm.name << ") ====" << "\n";
    for(int i=0;i<32;++i){
        cout << 'R' << i << '=' << vm.cpu.r[i] << "\n";
    }
    cout << "PC=" << vm.cpu.pc << "\n";
    cout << "HI=" << vm.cpu.hi << "\n";
    cout << "LO=" << vm.cpu.lo << "\n";
    cout << string(48,'-') << "\n";
}

static bool sendAll(int fd, const void* buf, size_t len){
    const char* p = static_cast<const char*>(buf);
    while(len){
        ssize_t w = ::send(fd, p, len, 0);
        if(w<=0) return false;
        p+=w; len-=w;
    }
    return true;
}
static bool recvAll(int fd, void* buf, size_t len){
    char* p = static_cast<char*>(buf);
    while(len){
        ssize_t r = ::recv(fd, p, len, 0);
        if(r<=0) return false;
        p+=r; len-=r;
    }
    return true;
}
static bool parseIpPort(const string& bracket, string& host, string& port){
    if (bracket.size()<3 || bracket.front()!='[' || bracket.back()!=']') return false;
    string inner = bracket.substr(1, bracket.size()-2);
    auto pos = inner.find(':'); if(pos==string::npos) return false;
    host = inner.substr(0,pos); port = inner.substr(pos+1);
    return !host.empty() && !port.empty();
}
static int connectTcp(const string& host, const string& port){
    addrinfo hints{}; hints.ai_family=AF_UNSPEC; hints.ai_socktype=SOCK_STREAM;
    addrinfo* res=nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res)!=0) return -1;
    int fd=-1;
    for (addrinfo* p=res; p; p=p->ai_next){
        fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd<0) continue;
        if (::connect(fd, p->ai_addr, p->ai_addrlen)==0) { freeaddrinfo(res); return fd; }
        ::close(fd); fd=-1;
    }
    freeaddrinfo(res);
    return -1;
}

static void execOne(VM &vm){
    if(vm.halted) return;
    if(vm.cpu.pc >= vm.prog.size()){ vm.halted=true; return; }
    const Instr &ins = vm.prog[vm.cpu.pc];
    auto &r = vm.cpu.r;
    auto rd = [&](int idx){ return r[idx]; };
    auto wr = [&](int idx, int64_t val){ if(idx!=0) r[idx]=val; };

    switch(ins.op){
        case Op::ADD:   wr(ins.rd, rd(ins.rs)+rd(ins.rt)); break;
        case Op::ADDI:  wr(ins.rt, rd(ins.rs)+ins.imm); break;
        case Op::SUB:   wr(ins.rd, rd(ins.rs)-rd(ins.rt)); break;
        case Op::AND:   wr(ins.rd, rd(ins.rs)&rd(ins.rt)); break;
        case Op::ANDI:  wr(ins.rt, rd(ins.rs)&ins.imm); break;
        case Op::OR:    wr(ins.rd, rd(ins.rs)|rd(ins.rt)); break;
        case Op::ORI:   wr(ins.rt, rd(ins.rs)|ins.imm); break;
        case Op::XOR:   wr(ins.rd, rd(ins.rs)^rd(ins.rt)); break;
        case Op::XORI:  wr(ins.rt, rd(ins.rs)^ins.imm); break;
        case Op::SLT:   wr(ins.rd, rd(ins.rs) < rd(ins.rt) ? 1:0); break;
        case Op::SLTI:  wr(ins.rt, rd(ins.rs) < ins.imm ? 1:0); break;
        case Op::MOV:   wr(ins.rd, rd(ins.rs)); break;
        case Op::MUL: {
            int64_t a = (int32_t)rd(ins.rs);
            int64_t b = (int32_t)rd(ins.rt);
            int64_t prod = a * b;
            int32_t lo32 = (int32_t)(prod & 0xFFFFFFFF);
            wr(ins.rd, (int64_t)lo32);
            break;
        }
        case Op::MULT: {
            int64_t a = (int32_t)rd(ins.rs);
            int64_t b = (int32_t)rd(ins.rt);
            long long prod = a * b;
            int32_t lo32 = (int32_t)(prod & 0xFFFFFFFF);
            int32_t hi32 = (int32_t)((unsigned long long)prod >> 32);
            vm.cpu.lo = (int64_t)lo32;
            vm.cpu.hi = (int64_t)hi32;
            break;
        }
        case Op::DIV: {
            int32_t num = (int32_t)rd(ins.rs);
            int32_t den = (int32_t)rd(ins.rt);
            if(den == 0) {
                cerr << "["<<vm.name<<"] DIV by zero: HI/LO unchanged\n";
            } else {
                int32_t q = num / den;
                int32_t rmd = num % den;
                vm.cpu.lo = (int64_t)q;
                vm.cpu.hi = (int64_t)rmd;
            }
            break;
        }
        case Op::SLL: {
            uint32_t v  = (uint32_t)(int32_t)rd(ins.rs);
            uint32_t sa = (uint32_t)(ins.imm) & 0x1F;
            uint32_t res = v << sa;
            wr(ins.rd, (int64_t)(int32_t)res);
            break;
        }
        case Op::SRL: {
            uint32_t v  = (uint32_t)(int32_t)rd(ins.rs);
            uint32_t sa = (uint32_t)(ins.imm) & 0x1F;
            uint32_t res = v >> sa;
            wr(ins.rd, (int64_t)(int32_t)res);
            break;
        }
        case Op::LI:    wr(ins.rt, (int64_t)(int32_t)ins.imm); break;
        case Op::DUMP:  dumpState(vm); break;
        case Op::SNAPSHOT: {
            if (!ensureParentDirExists(ins.sarg, vm.name)) break;
            ofstream out(ins.sarg, ios::binary);
            if(!out){ cerr << "["<<vm.name<<"] SNAPSHOT: cannot open '"<<ins.sarg<<"'\n"; break; }
            CPU snap = vm.cpu;
            if (snap.pc < vm.prog.size()) snap.pc += 1; // resume after SNAPSHOT
            out.write((const char*)&snap, sizeof(snap));
            if(!out.good()){ cerr << "["<<vm.name<<"] SNAPSHOT: write error for '"<<ins.sarg<<"'\n"; }
            else { cout << "["<<vm.name<<"] SNAPSHOT saved to '"<<ins.sarg<<"'\n"; }
            break;
        }
        case Op::MIGRATE: {
            string host, port;
            if (!parseIpPort(ins.sarg, host, port)){
                cerr << "["<<vm.name<<"] MIGRATE: bad address format '"<<ins.sarg<<"' (use [IP:PORT])\n";
                break;
            }

            // Retry connect for ~2s (20 x 100ms)
            int fd = -1;
            for (int attempt = 0; attempt < 20; ++attempt) {
                fd = connectTcp(host, port);
                if (fd >= 0) break;
                usleep(100 * 1000); // 100ms
            }
            if (fd < 0) {
                cerr << "["<<vm.name<<"] MIGRATE: connect failed to " << host << ":" << port << "\n";
                // Policy: keep running locally if migration fails
                break;
            }

            // Build CPU state that resumes AFTER MIGRATE
            CPU snap = vm.cpu;
            if (snap.pc < vm.prog.size()) snap.pc += 1;

            // Wire: "MMIG1" | u32 lines | (u32 len + bytes)* | CPU blob
            const char magic[5] = {'M','M','I','G','1'};
            uint32_t n = (uint32_t)vm.source_lines.size();

            bool ok = true;
            ok = ok && sendAll(fd, magic, 5);
            ok = ok && sendAll(fd, &n, sizeof(n));
            for (const auto& line : vm.source_lines) {
                uint32_t L = (uint32_t)line.size();
                ok = ok && sendAll(fd, &L, sizeof(L));
                if (L) ok = ok && sendAll(fd, line.data(), L);
                if(!ok) break;
            }
            ok = ok && sendAll(fd, &snap, sizeof(snap));

            if(!ok){
                cerr << "["<<vm.name<<"] MIGRATE: network send failed to " << host << ":" << port << "\n";
            } else {
                cout << "["<<vm.name<<"] MIGRATE: sent to " << host << ":" << port << ", halting local VM\n";
                vm.halted = true; // local VM stops; remote continues
            }
            ::close(fd);
            break;
        }
        case Op::NOP: default: break;
    }
    vm.cpu.pc++;
}

// --------------------------- Config & CLI ---------------------------
struct CLI {
    vector<string> vmConfigFiles;
    vector<string> vmSnapshots;
    int serverPort{-1};         // -1 = no receiver
    bool receiverOnly{false};
};

static bool loadVMConfig(const string &path, string &vmBinaryOut, int &sliceOut, bool &hasSliceOut){
    hasSliceOut = false; vmBinaryOut.clear();
    ifstream in(path);
    if(!in){ cerr << "Config: cannot open '"<<path<<"'\n"; return false; }
    string line;
    while(getline(in,line)){
        auto pos=line.find('#'); if(pos!=string::npos) line=line.substr(0,pos);
        line=trim(line); if(line.empty()) continue;
        auto eq=line.find('='); if(eq==string::npos){ cerr<<"Config: bad line '"<<line<<"' in "<<path<<"\n"; continue; }
        string k=trim(line.substr(0,eq)); string v=trim(line.substr(eq+1));
        if(k=="vm_binary") {
            vmBinaryOut = v;
        } else if(k=="vm_exec_slice_in_instructions") {
            try { sliceOut = stoi(v); hasSliceOut = true; }
            catch(...) { cerr<<"Config: invalid slice '"<<v<<"' in "<<path<<"\n"; }
        } else { /* ignore unknown keys */ }
    }
    if(vmBinaryOut.empty()){
        cerr << "Config: 'vm_binary' missing in " << path << "\n";
        return false;
    }
    return true;
}

static CLI parseCLI(int argc, char **argv){
    CLI cli;
    deque<string> pendingSnaps;

    auto attachSnapshotToAvailableVM = [&](const string& snap){
        for (int i = (int)cli.vmSnapshots.size() - 1; i >= 0; --i) {
            if (cli.vmSnapshots[i].empty()) { cli.vmSnapshots[i] = snap; return; }
        }
        pendingSnaps.push_back(snap);
    };

    for(int i=1;i<argc;++i){
        string a=argv[i];
        if((a=="-v" || a=="--vm") && i+1<argc){
            string cfg = argv[++i];
            cli.vmConfigFiles.push_back(cfg);
            if (!pendingSnaps.empty()) { cli.vmSnapshots.push_back(pendingSnaps.front()); pendingSnaps.pop_front(); }
            else { cli.vmSnapshots.push_back(""); }
        }
        else if((a=="-s" || a=="--snapshot") && i+1<argc){
            string snap = argv[++i];
            attachSnapshotToAvailableVM(snap);
        }
        else if((a=="-p" || a=="--port") && i+1<argc){
            try { cli.serverPort = stoi(argv[++i]); }
            catch(...) { cerr<<"Bad port after -p\n"; exit(1); }
        }
        else if(a=="-h"||a=="--help"){
            cout <<
              "Usage:\n"
              "  Sender mode:  ./vmm -v <config_vm1> [-s <snap1>] [-v <config_vm2> [-s <snap2>]] ...\n"
              "  Receiver:     ./vmm -p <port>\n"
              "Notes:\n"
              "  - Mixed -s/-v order supported. Example: -s s1 -v c1 -v c2 -s s2\n"
              "  - DUMP prints R0..R31, PC, HI, LO (one per line)\n";
            exit(0);
        }
        else{
            cerr << "Unknown or incomplete arg: "<<a<<"\n";
            exit(1);
        }
    }

    if (!pendingSnaps.empty()) {
        cerr << "[VMM] Warning: " << pendingSnaps.size()
             << " snapshot argument(s) not matched to any -v\n";
    }

    if (cli.vmConfigFiles.empty() && cli.serverPort < 0) {
        cerr << "No VMs (-v) and no receiver port (-p). See -h.\n"; exit(1);
    }
    if (!cli.vmConfigFiles.empty() && cli.serverPort >= 0) {
        cerr << "Do not mix sender (-v) and receiver (-p) in one run (simplified design).\n"; exit(1);
    }
    cli.receiverOnly = (cli.vmConfigFiles.empty() && cli.serverPort >= 0);
    return cli;
}

static void restoreSnapshotIfAny(VM &vm, const string &snap){
    if(snap.empty()) return;
    ifstream in(snap, ios::binary);
    if(!in){ cerr << "["<<vm.name<<"] Cannot open snapshot '"<<snap<<"' (starting from beginning)\n"; return; }
    CPU cpu{}; in.read((char*)&cpu, sizeof(cpu));
    if(in.gcount()!= (std::streamsize)sizeof(cpu)){
        cerr << "["<<vm.name<<"] Snapshot read error (starting from beginning)\n"; return;
    }
    vm.cpu = cpu;
    cout << "["<<vm.name<<"] Restored from snapshot '"<<snap<<"' (pc="<<vm.cpu.pc<<")\n";
}

// --------------------------- Receiver (Phase 3) ---------------------------
static bool runReceiver(uint16_t port){
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s<0){ cerr << "[RECV] socket() failed: " << strerror(errno) << "\n"; return false; }
    int one=1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_addr.s_addr=INADDR_ANY; addr.sin_port=htons(port);
    if (::bind(s, (sockaddr*)&addr, sizeof(addr))<0){ cerr << "[RECV] bind failed on port "<<port<<": " << strerror(errno) << "\n"; ::close(s); return false; }
    if (::listen(s, 1)<0){ cerr << "[RECV] listen failed: " << strerror(errno) << "\n"; ::close(s); return false; }

    cout << "[RECV] Listening on port " << port << " ...\n";
    int c = ::accept(s, nullptr, nullptr);
    if (c<0){ cerr << "[RECV] accept failed: " << strerror(errno) << "\n"; ::close(s); return false; }

    char magic[5];
    if(!recvAll(c, magic, 5) || strncmp(magic,"MMIG1",5)!=0){
        cerr << "[RECV] bad migration header\n"; ::close(c); ::close(s); return false;
    }
    uint32_t n=0;
    if(!recvAll(c, &n, sizeof(n))){ cerr << "[RECV] read line count failed\n"; ::close(c); ::close(s); return false; }

    vector<string> lines; lines.reserve(n);
    for (uint32_t i=0; i<n; ++i){
        uint32_t L=0;
        if(!recvAll(c, &L, sizeof(L))){ cerr << "[RECV] read line len failed\n"; ::close(c); ::close(s); return false; }
        string line(L, '\0');
        if(L && !recvAll(c, line.data(), L)){ cerr << "[RECV] read line data failed\n"; ::close(c); ::close(s); return false; }
        lines.push_back(line);
    }
    CPU cpu{};
    if(!recvAll(c, &cpu, sizeof(cpu))){ cerr << "[RECV] read CPU failed\n"; ::close(c); ::close(s); return false; }
    ::close(c); ::close(s);

    VM vm; vm.name = "vm_migrated";
    if(!parseProgramFromLines(lines, vm.prog, vm.name)){
        cerr << "[RECV] parse program failed\n"; return false;
    }
    vm.source_lines = lines;
    vm.cpu = cpu;

    cout << "[RECV] Received VM. Resuming at pc="<<vm.cpu.pc<<"\n";
    // single-VM run
    while(!vm.halted){
        execOne(vm);
        if(vm.cpu.pc >= vm.prog.size()) vm.halted=true;
    }
    cout << "[RECV] VM finished (pc="<<vm.cpu.pc<<")\n";
    return true;
}

// --------------------------- Scheduler ---------------------------
struct Config { int slice{5}; bool sliceSet{false}; };

int main(int argc, char **argv){
    ios::sync_with_stdio(false); cin.tie(nullptr);

    CLI cli = parseCLI(argc, argv);

    if (cli.receiverOnly) {
        uint16_t port = static_cast<uint16_t>(cli.serverPort);
        bool ok = runReceiver(port);
        return ok ? 0 : 1;
    }

    Config cfg;
    vector<VM> vms;

    for(size_t i=0;i<cli.vmConfigFiles.size();++i){
        const string &cfgPath = cli.vmConfigFiles[i];
        string vmBinary; int sliceCandidate=cfg.slice; bool hasSlice=false;
        if(!loadVMConfig(cfgPath, vmBinary, sliceCandidate, hasSlice)) return 2;
        if(hasSlice){ cfg.slice = sliceCandidate; cfg.sliceSet = true; }

        VM vm; vm.name = string("vm")+to_string(i+1);
        if(!parseProgram(vmBinary, vm.prog, vm.name, &vm.source_lines)) return 3;
        restoreSnapshotIfAny(vm, cli.vmSnapshots[i]);
        vms.push_back(std::move(vm));
    }

    size_t alive = vms.size();
    size_t idx=0;
    while(alive>0){
        VM &vm = vms[idx];
        if(!vm.halted){
            int slice=cfg.slice;
            for(int step=0; step<slice && !vm.halted; ++step){
                execOne(vm);
                if(vm.cpu.pc >= vm.prog.size()) vm.halted=true;
            }
            if(vm.halted){ cout << "["<<vm.name<<"] Execution finished (pc="<<vm.cpu.pc<<")\n"; }
        }
        alive = 0; for(auto &x: vms) if(!x.halted) ++alive;
        idx = (idx+1) % vms.size();
        if(alive==0) break;
    }

    cout << "All VMs finished execution.\n";
    return 0;
}
