# MIPS Virtual Machine Monitor (VMM)

A software-based hypervisor that emulates a MIPS processor at the instruction level, supporting multi-VM scheduling, state persistence, and live migration over TCP.

## Table of Contents

- [Overview](#overview)
- [Architecture](#architecture)
- [Features](#features)
- [Build Instructions](#build-instructions)
- [Usage](#usage)
- [Instruction Set Architecture](#instruction-set-architecture)
- [Configuration](#configuration)
- [Snapshot and Restore](#snapshot-and-restore)
- [Live Migration](#live-migration)
- [Examples](#examples)
- [Project Structure](#project-structure)
- [Implementation Details](#implementation-details)
- [Testing](#testing)

## Overview

This project implements a **Virtual Machine Monitor (VMM)** that emulates MIPS CPU execution at the instruction level. It demonstrates core virtualization concepts including CPU emulation, multi-VM scheduling, state serialization, and network-based VM migration.

### Key Capabilities

- **CPU Emulation**: Full MIPS instruction-level emulation with 32 registers, program counter (PC), and HI/LO registers
- **Multi-VM Support**: Time-sliced scheduling of multiple virtual machines in a single process
- **State Persistence**: Snapshot and restore VM processor state to/from disk
- **Live Migration**: Transfer running VMs between hosts over TCP/IP networks

## Architecture

The VMM is organized into four conceptual layers:

### Layer 1: CPU Emulator
- Maintains 32 general-purpose registers (R0-R31)
- Program Counter (PC) for instruction sequencing
- HI/LO registers for multiply/divide operations
- Enforces MIPS semantics (R0 is always zero)

### Layer 2: Virtual Machine Abstraction
- Each VM contains:
  - Private CPU state
  - Program instructions
  - Source code representation
  - Execution status

### Layer 3: Hypervisor Scheduler
- Round-robin time-sliced execution
- Configurable instruction slice per VM
- Maintains isolation between VMs

### Layer 4: Persistence & Distribution
- Binary state serialization for snapshots
- TCP-based state transfer for migration
- Network protocol for distributed execution

## Features

### Instruction-Level Emulation
Supports a comprehensive MIPS instruction subset including arithmetic, logical, shift, and multiply/divide operations.

### Multi-VM Time Slicing
Execute multiple VMs concurrently with configurable quantum (instruction slice), simulating true concurrent execution through interleaved scheduling.

### Processor State Management
- Dump complete CPU state (all registers, PC, HI, LO)
- Save state to binary snapshot files
- Restore VMs from previously saved snapshots

### Network Migration
Migrate running VMs between physical hosts:
- Sender serializes program and CPU state
- Receiver reconstructs VM and continues execution
- Seamless transfer over TCP sockets

## Build Instructions

### Prerequisites
- C++17 compatible compiler (GCC 7+ or Clang 5+)
- POSIX-compliant operating system (Linux, macOS)
- Standard networking libraries

### Compilation

```bash
g++ -std=c++17 -O2 -Wall -Wextra -o myvmm vmm.cc
```

For older GCC versions, you may need to explicitly link the filesystem library:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -o myvmm vmm.cc -lstdc++fs
```

## Usage

### Sender Mode (Normal Execution)

Run one or more VMs from configuration files:

```bash
./myvmm -v config_vm1.cfg
```

Run multiple VMs with time slicing:

```bash
./myvmm -v config_vm1.cfg -v config_vm2.cfg
```

Restore from snapshot:

```bash
./myvmm -v config_vm1.cfg -s snapshot_vm1.bin
```

Mixed configuration and snapshot arguments:

```bash
./myvmm -v config_vm1.cfg -s snap1.bin -v config_vm2.cfg -s snap2.bin
```

### Receiver Mode (Migration Target)

Start a receiver to accept migrated VMs:

```bash
./myvmm -p 9100
```

The receiver listens on the specified port and waits for an incoming VM migration.

### Command-Line Options

| Option | Argument | Description |
|--------|----------|-------------|
| `-v, --vm` | `<config>` | Load VM from configuration file |
| `-s, --snapshot` | `<file>` | Restore VM from snapshot (pairs with preceding `-v`) |
| `-p, --port` | `<port>` | Run in receiver mode on specified port |
| `-h, --help` | - | Display help message |

### Important Notes

- Sender and receiver modes are mutually exclusive
- Multiple `-v` and `-s` arguments can be mixed in any order
- Snapshots automatically associate with the nearest preceding or following `-v` argument

## Instruction Set Architecture

### Arithmetic Operations

| Instruction | Format | Description |
|-------------|--------|-------------|
| `ADD` | `ADD rd, rs, rt` | rd = rs + rt |
| `ADDI` | `ADDI rt, rs, imm` | rt = rs + imm |
| `SUB` | `SUB rd, rs, rt` | rd = rs - rt |
| `MOV` | `MOV rd, rs` | rd = rs |
| `LI` | `LI rt, imm` | rt = imm (pseudo-instruction) |

### Logical Operations

| Instruction | Format | Description |
|-------------|--------|-------------|
| `AND` | `AND rd, rs, rt` | rd = rs & rt |
| `ANDI` | `ANDI rt, rs, imm` | rt = rs & imm |
| `OR` | `OR rd, rs, rt` | rd = rs \| rt |
| `ORI` | `ORI rt, rs, imm` | rt = rs \| imm |
| `XOR` | `XOR rd, rs, rt` | rd = rs ^ rt |
| `XORI` | `XORI rt, rs, imm` | rt = rs ^ imm |
| `SLT` | `SLT rd, rs, rt` | rd = (rs < rt) ? 1 : 0 |
| `SLTI` | `SLTI rt, rs, imm` | rt = (rs < imm) ? 1 : 0 |

### Shift Operations

| Instruction | Format | Description |
|-------------|--------|-------------|
| `SLL` | `SLL rd, rs, sa` | rd = rs << sa (logical left) |
| `SRL` | `SRL rd, rs, sa` | rd = rs >> sa (logical right) |

### Multiply/Divide Operations

| Instruction | Format | Description |
|-------------|--------|-------------|
| `MUL` | `MUL rd, rs, rt` | rd = (rs * rt) [low 32 bits] |
| `MULT` | `MULT rs, rt` | {HI, LO} = rs * rt [64-bit result] |
| `DIV` | `DIV rs, rt` | LO = rs / rt, HI = rs % rt |

### Special Operations

| Instruction | Format | Description |
|-------------|--------|-------------|
| `DUMP_PROCESSOR_STATE` | `DUMP_PROCESSOR_STATE` | Print all register values, PC, HI, LO |
| `SNAPSHOT` | `SNAPSHOT filename` | Save CPU state to binary file |
| `MIGRATE` | `MIGRATE [ip:port]` | Transfer VM to remote receiver |

### Register Conventions

- **R0** - Always contains zero (writes are ignored)
- **R1-R31** - General-purpose 64-bit signed integer registers
- **PC** - Program Counter (instruction pointer)
- **HI/LO** - High/Low registers for multiply/divide results

### Assembly Syntax

- Instructions are case-insensitive
- Registers can be specified as: `r1`, `R1`, `$1`, `$r1`, `$R1`, `$zero`
- Immediate values are decimal integers
- Comments start with `#`
- Labels must start at beginning of line, followed by `:`, optionally with instruction on same line
- Operands separated by commas and/or whitespace

Example:
```assembly
# Initialize values
start:  LI r1, 100
        LI r2, 50

# Arithmetic
        ADD r3, r1, r2      # r3 = r1 + r2
        SUB r4, r1, r2      # r4 = r1 - r2

# Output state
        DUMP_PROCESSOR_STATE
```

## Configuration

### VM Configuration File Format

Each VM requires a configuration file with the following keys:

```
vm_binary=<path_to_assembly_file>
vm_exec_slice_in_instructions=<number>
```

### Configuration Keys

| Key | Required | Description |
|-----|----------|-------------|
| `vm_binary` | Yes | Path to assembly source file |
| `vm_exec_slice_in_instructions` | No | Number of instructions to execute per VM quantum (default: 5) |

### Notes on Configuration

- Lines starting with `#` are comments
- Format: `key=value`
- The `vm_exec_slice_in_instructions` setting applies globally—the last value encountered is used for all VMs
- Unknown keys are silently ignored

### Example Configuration

```
# VM Configuration
vm_binary=examples/vm1.asm
vm_exec_slice_in_instructions=20
```

## Snapshot and Restore

### Creating Snapshots

Use the `SNAPSHOT` instruction within your assembly program:

```assembly
LI r1, 42
ADDI r2, r1, 8
SNAPSHOT snapshots/my_vm.snap
ADDI r3, r2, 10
DUMP_PROCESSOR_STATE
```

### Snapshot Behavior

- Saves complete CPU state: all 32 registers, PC, HI, LO
- State is written in binary format
- PC is saved as **PC+1** so execution resumes after the SNAPSHOT instruction
- Parent directories are automatically created if they don't exist

### Restoring from Snapshot

Start VM with the `-s` option:

```bash
./myvmm -v config.cfg -s snapshots/my_vm.snap
```

Execution continues from where the snapshot was taken.

### Use Cases

- **Checkpointing**: Save state at critical points
- **Fault Recovery**: Restore after failures
- **Debugging**: Replay execution from specific states
- **State Analysis**: Examine CPU state at various execution points

## Live Migration

### Overview

Live migration allows transferring a running VM from one host to another without losing state.

### Migration Protocol

1. **Sender** executes `MIGRATE [ip:port]` instruction
2. Sender connects to receiver on specified address
3. Sender serializes and transmits:
   - Magic header: "MMIG1"
   - Program source code (line count + lines)
   - CPU state with PC incremented to resume after MIGRATE
4. Sender halts local VM on successful transmission
5. **Receiver** reconstructs VM and continues execution

### Setting Up Migration

#### Start Receiver

```bash
# On target machine
./myvmm -p 9100
```

#### Sender Assembly Code

```assembly
LI r1, 100
ADDI r2, r1, 50
MIGRATE [192.168.1.100:9100]
ADD r3, r1, r2      # This executes on receiver
DUMP_PROCESSOR_STATE
```

#### Run Sender

```bash
# On source machine
./myvmm -v config_with_migrate.cfg
```

### Network Protocol Details

**Wire Format:**
```
MMIG1                      # 5-byte magic header
<uint32_t line_count>      # Number of source lines
  <uint32_t length>        # Length of line N
  <char[] line_data>       # Line N text
  ...                      # Repeat for all lines
<CPU blob>                 # Binary CPU state (sizeof(CPU))
```

### Migration Semantics

- **Connection Retry**: Sender attempts connection for ~2 seconds (20 retries at 100ms intervals)
- **Failure Handling**: If connection fails, VM continues locally
- **Execution Continuity**: PC advances past MIGRATE before transmission, so receiver continues at next instruction
- **Single Transfer**: Receiver accepts one VM per invocation

### Use Cases

- **Load Balancing**: Move VMs to less loaded hosts
- **Maintenance**: Migrate VMs off hosts requiring downtime
- **Fault Tolerance**: Move VMs away from failing hardware
- **Resource Optimization**: Consolidate VMs for efficiency

## Examples

### Example 1: Basic Arithmetic

```assembly
# File: basic.asm
LI r1, 10
LI r2, 20
ADD r3, r1, r2
DUMP_PROCESSOR_STATE
```

Configuration:
```
vm_binary=basic.asm
```

Run:
```bash
./myvmm -v basic.cfg
```

### Example 2: Multi-VM Execution

**VM1 (fast.asm):**
```assembly
LI r1, 100
ADDI r2, r1, 1
ADDI r3, r2, 1
DUMP_PROCESSOR_STATE
```

**VM2 (slow.asm):**
```assembly
LI r10, 200
ADDI r11, r10, 1
ADDI r12, r11, 1
ADDI r13, r12, 1
ADDI r14, r13, 1
DUMP_PROCESSOR_STATE
```

Run both with time slicing:
```bash
./myvmm -v fast.cfg -v slow.cfg
```

### Example 3: Snapshot Workflow

**Program (with_snap.asm):**
```assembly
LI r1, 42
SNAPSHOT state1.snap
ADDI r1, r1, 10
SNAPSHOT state2.snap
DUMP_PROCESSOR_STATE
```

First run (creates snapshots):
```bash
./myvmm -v with_snap.cfg
```

Restore from first checkpoint:
```bash
./myvmm -v with_snap.cfg -s state1.snap
```

### Example 4: Live Migration

**Sender program (migrate.asm):**
```assembly
LI r1, 999
MIGRATE [127.0.0.1:9100]
ADDI r1, r1, 1
DUMP_PROCESSOR_STATE
```

Terminal 1 (receiver):
```bash
./myvmm -p 9100
```

Terminal 2 (sender):
```bash
./myvmm -v migrate.cfg
```

Output shows migration and continuation on receiver.

## Project Structure

```
.
├── vmm.cc                      # Main VMM implementation (single file)
├── myvmm                       # Compiled binary
├── run_tests.sh                # Test suite
├── README.md                   # This file
├── configs/
│   └── config.txt              # Example configuration
├── examples/
│   ├── vm1.asm                 # Example assembly program 1
│   └── vm2.asm                 # Example assembly program 2
├── input_files/                # Additional input files
├── tests/
│   ├── configs/                # Test configuration files
│   │   ├── p1_basic.cfg
│   │   ├── p2_shifts.cfg
│   │   ├── p3_mul_div.cfg
│   │   ├── p4_li.cfg
│   │   ├── p5_vm1.cfg
│   │   ├── p5_vm2.cfg
│   │   ├── p6_snap_restore.cfg
│   │   ├── p6_snap_source.cfg
│   │   └── P8_sender.cfg
│   ├── expected/               # Expected test outputs
│   ├── programs/               # Test assembly programs
│   │   ├── p1_basic.txt
│   │   ├── p2_shifts.txt
│   │   ├── p3_mul_div.txt
│   │   ├── p4_li.txt
│   │   ├── p5_vm1.txt
│   │   ├── p5_vm2.txt
│   │   ├── p6_snap_source.txt
│   │   ├── P8_receiver_runner.txt
│   │   └── P8_sender.txt
│   └── tmp/                    # Temporary test outputs
└── snapshots/                  # Snapshot storage (created automatically)
```

## Implementation Details

### CPU State Representation

```cpp
struct CPU {
    array<int64_t, 32> r;    // R0-R31 registers
    uint64_t pc;             // Program counter
    int64_t hi, lo;          // Multiply/divide results
};
```

### Virtual Machine Structure

```cpp
struct VM {
    string name;                 // VM identifier
    vector<Instr> prog;          // Parsed instructions
    vector<string> source_lines; // Original source (for migration)
    CPU cpu;                     // Processor state
    bool halted;                 // Execution status
};
```

### Instruction Representation

```cpp
struct Instr {
    Op op;                // Operation type
    int rd, rs, rt;       // Register operands
    long long imm;        // Immediate value
    string sarg;          // String argument (filename, address)
    string raw;           // Original source line
};
```

### Execution Model

The VMM uses a fetch-decode-execute cycle:

1. **Fetch**: Retrieve instruction at PC
2. **Decode**: Parse opcode and operands
3. **Execute**: Perform operation, update CPU state
4. **Advance**: Increment PC

For multi-VM scheduling:
```
while any VM is alive:
    for each VM:
        execute N instructions (time slice)
        if VM completed:
            mark as halted
    remove halted VMs from scheduling
```

### Register Zero Enforcement

All write operations check the destination register:
```cpp
auto wr = [&](int idx, int64_t val) {
    if (idx != 0) r[idx] = val;  // R0 is read-only
};
```

### Snapshot File Format

Binary format containing CPU struct:
```
[64-bit R0] [64-bit R1] ... [64-bit R31]
[64-bit PC] [64-bit HI] [64-bit LO]
```

Total size: 34 × 8 = 272 bytes

### Migration Wire Protocol

```
5 bytes: "MMIG1"                     # Magic header
4 bytes: uint32_t line_count         # Source line count
For each line:
    4 bytes: uint32_t line_length    # Line length
    N bytes: char[] line_data        # Line content
272 bytes: CPU struct                # CPU state
```

### Error Handling

- **Parse Errors**: Reported with VM name and line number
- **Division by Zero**: Prints warning, leaves HI/LO unchanged
- **File I/O Errors**: Reports error, continues execution when possible
- **Network Errors**: Prints error, local VM continues if migration fails
- **Missing Configuration**: Exits with error code

### Register Name Parsing

Supports multiple register naming conventions:
- Bare number: `0`, `15`, `31`
- With r prefix: `r0`, `r15`, `R31`
- With $ prefix: `$0`, `$15`, `$31`
- Dollar and r: `$r0`, `$R15`
- Special names: `$zero` (register 0)

### Label Support

Labels can appear at the start of lines:
```assembly
loop: ADDI r1, r1, 1
      SLT r2, r1, r3
```

Labels are stripped during parsing and do not affect execution (no branch instructions).

## Testing

### Running the Test Suite

Execute all tests:
```bash
./run_tests.sh
```

### Test Categories

1. **P1 - Basic Operations**: Arithmetic and logical operations
2. **P2 - Shift Operations**: SLL and SRL instructions
3. **P3 - Multiply/Divide**: MUL, MULT, DIV operations
4. **P4 - LI Pseudo-op**: Load immediate testing
5. **P5 - Multi-VM**: Time-sliced execution of multiple VMs
6. **P6 - Snapshot/Restore**: State serialization and restoration
7. **P8 - Live Migration**: Network-based VM transfer

### Test Validation

Tests compare output against expected results in `tests/expected/` directory. Key register values are extracted and diffed.

### Writing Custom Tests

1. Create assembly program in `tests/programs/`
2. Create configuration in `tests/configs/`
3. Run manually and capture output
4. Extract relevant output to `tests/expected/`
5. Add test case to `run_tests.sh`

## Technical Concepts Demonstrated

### Systems Programming
- Low-level CPU state management
- Binary file I/O
- Network socket programming
- Process lifecycle management

### Virtualization
- Instruction-level emulation
- Multi-tenant isolation
- Time-sliced scheduling
- State serialization

### Computer Architecture
- Register file implementation
- Instruction decoding
- Pipeline simulation (fetch-decode-execute)
- Memory-mapped register operations

### Distributed Systems
- State migration protocols
- Network serialization
- Fault tolerance (migration failure handling)
- Client-server architecture

## Limitations and Simplifications

- **No Memory**: Only registers are emulated; no RAM or address space
- **No Branches**: No jump, branch, or subroutine instructions
- **Single-Threaded**: VMs execute sequentially within a single process
- **Limited ISA**: Subset of MIPS instructions only
- **No Interrupts**: No interrupt handling or exceptions
- **Synchronous Migration**: Sender blocks during migration
- **Single Migration**: Receiver accepts one VM per invocation

## Future Enhancements

Potential extensions to the project:

1. **Memory Emulation**: Add RAM with load/store instructions
2. **Control Flow**: Implement branches, jumps, and subroutines
3. **Virtual Devices**: Emulate I/O devices (disk, network, console)
4. **Performance Metrics**: Track instruction count, execution time, context switches
5. **Debugging Support**: Breakpoints, single-stepping, register inspection
6. **Advanced Scheduling**: Priority-based or fair-share scheduling
7. **Checkpointing**: Automatic periodic snapshots
8. **Multi-Receiver**: Support multiple concurrent migrations
9. **State Diff**: Incremental snapshots to reduce overhead
10. **JIT Compilation**: Dynamic binary translation for performance

## Educational Value

This project demonstrates:

- **Operating Systems**: Process scheduling, context switching, isolation
- **Computer Architecture**: CPU design, instruction sets, register files
- **Distributed Systems**: State transfer, network protocols, fault tolerance
- **Systems Programming**: Low-level C++, binary serialization, POSIX APIs

Suitable for coursework in operating systems, computer architecture, or systems programming.

## License

Academic project for educational purposes.

## Author

Developed as part of coursework for distributed systems and virtualization.

## Acknowledgments

Based on concepts from modern hypervisors including QEMU, KVM, and VMware ESXi, adapted for educational instruction-level emulation.
