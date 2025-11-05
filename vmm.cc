/*
 * Example usage:
 *   1. Run and create a snapshot when SNAPSHOT <filename> is encountered:
 *        ./vmm -v config_vm1.txt
 *
 *      Example assembly (vm1.txt):
 *          ADDI r1, r0, 5
 *          ADDI r2, r0, 3
 *          SNAPSHOT snapshots/vm1.snap
 *          ADD  r3, r1, r2
 *          DUMP_PROCESSOR_STATE
 *
 *      This saves CPU state (registers, PC, HI, LO) into 'snapshots/vm1.snap'.
 *
 *   2. Resume execution from a snapshot instead of starting fresh:
 *        ./vmm -v config_vm1.txt -s snapshots/vm1.snap
 *
 *      The VM will load CPU state from 'snapshots/vm1.snap' and continue
 *      executing from the instruction after the SNAPSHOT command.
 *
 * Notes:
 *   - Snapshot files are written in binary format (raw CPU struct).
 *   - The same assembly program must be used when restoring from a snapshot.
 */


#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <deque>
#include <filesystem>

using namespace std;

//  Utility functions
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

static bool ensureParentDirExists(const string& filepath, const string& vmname){
    error_code ec;
    filesystem::path p(filepath);
    filesystem::path dir = p.parent_path();   // may be empty if just "vm1.snap"
    if (dir.empty()) return true;                  // no parent → nothing to create
    if (filesystem::exists(dir, ec)) return !ec;
    if (filesystem::create_directories(dir, ec)) return true;
    cerr << "[" << vmname << "] SNAPSHOT: cannot create directory '"
              << dir.string() << "': " << ec.message() << "\n";
    return false;
}

// ISA
enum class Op {
    NOP,
    ADD, ADDI, SUB,
    AND, ANDI, OR, ORI, XOR, XORI,
    SLT, SLTI,
    MOV,
    MUL,
    MULT,
    DIV,
    SLL,
    SRL,
    LI,
    DUMP,
    SNAPSHOT, // TODO: Phase 2
    MIGRATE   // TODO: Phase 3
};

struct Instr{
    Op op{Op::NOP};
    int rd{-1}, rs{-1}, rt{-1};
    long long imm{0};
    string sarg;
    string raw;
};

// CPU/VM State Structs
struct CPU {
    array<int64_t,32> r{};
    uint64_t pc{0};
    int64_t hi{0}, lo{0};
};

struct VM {
    string name;
    vector<Instr> prog;
    CPU cpu;
    bool halted{false};
};

// Parser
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
    if(t=="SLL") return Op::SLL;
    if(t=="SRL") return Op::SRL;
    if(t=="LI") return Op::LI;
    if(t=="DUMP_PROCESSOR_STATE" || t=="DUMP") return Op::DUMP;
    if(t=="SNAPSHOT") return Op::SNAPSHOT;
    if(t=="MIGRATE") return Op::MIGRATE;
    if(t.empty()) return Op::NOP;
    return Op::NOP;
}

static bool parseProgram(const string &path, vector<Instr> &out, string vmname){
    ifstream in(path);
    if(!in) { cerr << "["<<vmname<<"] Failed to open "<<path<<"\n"; return false; }
    string line; size_t lineno=0; 
    while(getline(in,line)){
        ++lineno;
        string raw=line;
        auto pos=line.find('#'); if(pos!=string::npos) line=line.substr(0,pos);
        line=trim(line); if(line.empty()) continue;
        auto cpos=line.find(':');
        if(cpos!=string::npos){
            string rest = trim(line.substr(cpos+1));
            if(rest.empty()) continue; else line=rest;
        }
        vector<string> toks = splitCommaWS(line);
        if(toks.empty()) continue;
        Instr ins; ins.raw=raw; ins.op = parseOp(toks[0]);
        auto needReg=[&](const string &tt){ int r=regIndex(tt); if(r<0){ cerr<<"["<<vmname<<":"<<lineno<<"] Invalid register: "<<tt<<"\n"; throw runtime_error("parse error"); } return r; };
        try{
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
                case Op::MUL: {
                    if(toks.size()!=4) throw runtime_error("format: MUL rd, rs, rt");
                    ins.rd = needReg(toks[1]);
                    ins.rs = needReg(toks[2]);
                    ins.rt = needReg(toks[3]);
                    break;
                }
                case Op::MULT: {
                    if(toks.size()!=3) throw runtime_error("format: MULT rs, rt");
                    ins.rs = needReg(toks[1]);
                    ins.rt = needReg(toks[2]);
                    break;
                }
                case Op::DIV: {
                    if(toks.size()!=3) throw runtime_error("format: DIV rs, rt");
                    ins.rs = needReg(toks[1]);
                    ins.rt = needReg(toks[2]);
                    break;
                }
                case Op::SLL: {
                    if(toks.size()!=4) throw runtime_error("format: SLL rd, rs, sa");
                    ins.rd = needReg(toks[1]);
                    ins.rs = needReg(toks[2]);
                    ins.imm = stoll(toks[3]);     // will be masked to 5 bits during exec
                    break;
                }
                case Op::SRL: {
                    if(toks.size()!=4) throw runtime_error("format: SRL rd, rs, sa");
                    ins.rd = needReg(toks[1]);
                    ins.rs = needReg(toks[2]);
                    ins.imm = stoll(toks[3]);     // will be masked to 5 bits during exec
                    break;
                }
                case Op::LI: {
                    if(toks.size()!=3) throw runtime_error("format: LI rt, imm");
                    ins.rt  = needReg(toks[1]);
                    ins.rs  = 0;
                    ins.imm = stoll(toks[2]);
                    break;
                }
                case Op::NOP: default: {
                    cerr << "["<<vmname<<":"<<lineno<<"] Warning: unknown/empty op: '"<<toks[0]<<"' (treated as NOP)\n";
                    break;
                }
            }
        }catch(const exception &e){
            cerr << "["<<vmname<<":"<<lineno<<"] Parse error: "<< e.what() << " | line: "<< raw <<"\n";
            return false;
        }
        out.push_back(ins);
    }
    return true;
}

// Execution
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
        case Op::DUMP:  dumpState(vm); break;
        case Op::SNAPSHOT: {
            if (!ensureParentDirExists(ins.sarg, vm.name)) break;
            ofstream out(ins.sarg, ios::binary);
            if(!out){ cerr << "["<<vm.name<<"] SNAPSHOT: cannot open '"<<ins.sarg<<"'\n"; break; }
            CPU snap = vm.cpu;
            if (snap.pc < vm.prog.size()) snap.pc += 1; // resume after SNAPSHOT
            out.write((char*)&snap, sizeof(snap));
            if(!out.good()){ cerr << "["<<vm.name<<"] SNAPSHOT: write error for '"<<ins.sarg<<"'\n"; }
            else { cout << "["<<vm.name<<"] SNAPSHOT saved to '"<<ins.sarg<<"'\n"; }
            break;
        }
        case Op::MIGRATE: {
            cout << "["<<vm.name<<"] MIGRATE requested to " << ins.sarg << " (stub in Phase 1)\n";
            break;
        }
        case Op::MUL: {
            int64_t a = (int32_t)rd(ins.rs);
            int64_t b = (int32_t)rd(ins.rt);
            int64_t prod = a * b;                 // full 64-bit math
            int32_t lo32 = (int32_t)(prod & 0xFFFFFFFF);
            wr(ins.rd, (int64_t)lo32);            // sign-extended when stored in int64_t reg file
            break;
        }
        case Op::MULT: {
            int64_t a = (int32_t)rd(ins.rs);
            int64_t b = (int32_t)rd(ins.rt);
            long long prod = a * b;               // full 64-bit math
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
                int32_t r = num % den;
                vm.cpu.lo = (int64_t)q;           // sign-extended storage
                vm.cpu.hi = (int64_t)r;
            }
            break;
        }
        case Op::SLL: {
            uint32_t v  = (uint32_t)(int32_t)rd(ins.rs);
            uint32_t sa = (uint32_t)(ins.imm) & 0x1F;         // only low 5 bits are used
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
        case Op::LI:
            wr(ins.rt, (int64_t)(int32_t)ins.imm);
            break;
        case Op::NOP: default: break;
    }
    vm.cpu.pc++;
}

// Config & CLI
struct Config { int slice{5}; bool sliceSet{false}; };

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
        } else {
            // ignore unknown keys
        }
    }
    if(vmBinaryOut.empty()){
        cerr << "Config: 'vm_binary' missing in " << path << "\n";
        return false;
    }
    return true;
}

struct CLI {
    vector<string> vmConfigFiles;
    vector<string> vmSnapshots;
};

static CLI parseCLI(int argc, char **argv){
    CLI cli;
    deque<string> pendingSnaps;

    auto attachSnapshotToAvailableVM = [&](const string& snap){
        // find most-recent VM without a snapshot
        for (int i = (int)cli.vmSnapshots.size() - 1; i >= 0; --i) {
            if (cli.vmSnapshots[i].empty()) {
                cli.vmSnapshots[i] = snap;
                return;
            }
        }
        // no VM available yet → queue for the next -v
        pendingSnaps.push_back(snap);
    };

    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if ((a == "-v" || a == "--vm") && i + 1 < argc) {
            string cfg = argv[++i];
            cli.vmConfigFiles.push_back(cfg);
            // consume a queued snapshot if present; else empty
            if (!pendingSnaps.empty()) {
                cli.vmSnapshots.push_back(pendingSnaps.front());
                pendingSnaps.pop_front();
            } else {
                cli.vmSnapshots.push_back("");
            }
        } else if ((a == "-s" || a == "--snapshot") && i + 1 < argc) {
            string snap = argv[++i];
            attachSnapshotToAvailableVM(snap);
        } else if (a == "-h" || a == "--help") {
            cout <<
              "Usage:\n"
              "  ./vmm -v <config_vm1> [-s <snap1>] -v <config_vm2> [-s <snap2>] ...\n"
              "  Mixed order supported, e.g.: -s snap1 -v config1 -v config2 -s snap2\n";
            exit(0);
        } else {
            cerr << "Unknown or incomplete arg: " << a << "\n";
            cout <<
              "Usage:\n"
              "  ./vmm -v <config_vm1> [-s <snap1>] -v <config_vm2> [-s <snap2>] ...\n"
              "  Mixed order supported, e.g.: -s snap1 -v config1 -v config2 -s snap2\n";
            exit(1);
        }
    }

    if (!pendingSnaps.empty()) {
        cerr << "[VMM] Warning: " << pendingSnaps.size()
                  << " snapshot argument(s) not matched to any -v\n";
    }
    if (cli.vmConfigFiles.empty()) {
        cerr << "No VMs provided. Use -v <vm_config>.\n";
        exit(1);
    }
    return cli;
}

static void restoreSnapshotIfAny(VM &vm, const string &snap){
    if(snap.empty()) return;
    ifstream in(snap, ios::binary);
    if(!in){ cerr << "["<<vm.name<<"] Cannot open snapshot '"<<snap<<"' (starting from beginning)\n"; return; }
    CPU cpu{}; in.read((char*)&cpu, sizeof(cpu));
    if(in.gcount()!= (streamsize)sizeof(cpu)){
        cerr << "["<<vm.name<<"] Snapshot read error (starting from beginning)\n"; return;
    }
    vm.cpu = cpu;
    cout << "["<<vm.name<<"] Restored from snapshot '"<<snap<<"' (pc="<<vm.cpu.pc<<")\n";
}

// Scheduler
int main(int argc, char **argv){
    ios::sync_with_stdio(false); cin.tie(nullptr);

    CLI cli = parseCLI(argc, argv);
    Config cfg;

    vector<VM> vms;
    for(size_t i=0;i<cli.vmConfigFiles.size();++i){
        const string &cfgPath = cli.vmConfigFiles[i];
        string vmBinary; int sliceCandidate=cfg.slice; bool hasSlice=false;
        if(!loadVMConfig(cfgPath, vmBinary, sliceCandidate, hasSlice)) return 2;
        if(hasSlice){ cfg.slice = sliceCandidate; cfg.sliceSet = true; }

        VM vm; vm.name = string("vm")+to_string(i+1);
        if(!parseProgram(vmBinary, vm.prog, vm.name)) return 3;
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
