#!/usr/bin/env bash
#!/usr/bin/env bash
set -euo pipefail

# Build the binary using default g++
echo "[tests] Building with g++..."
g++ -std=c++17 -O2 -Wall -Wextra -o myvmm vmm.cpp
echo "[tests] Build complete."

BIN=./myvmm

mkdir -p tests/tmp
rm -rf tests/tmp/*

pass() { echo "✅ $1"; }
fail() { echo "❌ $1"; exit 1; }

# Helpers to extract key lines
grep_regs() { grep -E '^(R[0-9]+=|HI=|LO=|PC=)'; }

# P1: basic
out=tests/tmp/p1.out
$BIN -v tests/configs/p1_basic.cfg > "$out"
diff -u <(grep_regs < "$out" | grep -E '^(R0=|R1=|R2=|R3=|R4=|R5=|R6=|R7=)') tests/expected/p1_basic.out && pass "p1_basic" || fail "p1_basic"

# P2: shifts
out=tests/tmp/p2.out
$BIN -v tests/configs/p2_shifts.cfg > "$out"
diff -u <(grep_regs < "$out" | grep -E '^(R7=|R12=|R8=|R13=|R14=)') tests/expected/p2_shifts.out && pass "p2_shifts" || fail "p2_shifts"

# P3: mul/div — verify HI/LO across multiple DUMPs
out=tests/tmp/p3.out
err=tests/tmp/p3.err
$BIN -v tests/configs/p3_mul_div.cfg > "$out" 2> "$err" || true

# Helper: assert HI/LO in the Nth DUMP block
check_dump() {
  local file="$1" idx="$2" exp_hi="$3" exp_lo="$4"
  awk -v IDX="$idx" -v EHI="$exp_hi" -v ELO="$exp_lo" '
    BEGIN { d=0; hi=""; lo="" }
    /^==== DUMP_PROCESSOR_STATE/ { d++; next }
    d==IDX && /^HI=/ { split($0,a,"="); hi=a[2] }
    d==IDX && /^LO=/ { split($0,a,"="); lo=a[2] }
    END {
      if (hi==EHI && lo==ELO) exit 0;
      printf("Dump #%d mismatch: expected HI=%s LO=%s, got HI=%s LO=%s\n", IDX, EHI, ELO, hi, lo);
      exit 1
    }
  ' "$file"
}

# 1) MUL result in a GPR
grep -q '^R3=-21$' "$out" && pass "p3: MUL -> R3=-21" || fail "p3: MUL -> R3"

# 2) After MULT (Dump #1): HI=-1, LO=-21
check_dump "$out" 1 -1 -21 && pass "p3: MULT -> HI/LO (-1/-21)" || fail "p3: MULT HI/LO"

# 3) After DIV 20/6 (Dump #2): HI=2, LO=3
check_dump "$out" 2 2 3 && pass "p3: DIV 20/6 -> HI/LO (2/3)" || fail "p3: DIV 20/6 HI/LO"

# 4) After DIV by zero (Dump #3): HI/LO unchanged (2/3)
check_dump "$out" 3 2 3 && pass "p3: DIV by zero -> HI/LO unchanged" || fail "p3: DIV by zero HI/LO"

# 5) Warning on stderr for div-by-zero (optional but nice)
grep -q 'DIV by zero' "$err" && pass "p3: div-by-zero warning" || echo "⚠️  p3: div-by-zero warning not found (ok)"

# P4: li + r0 immutability
out=tests/tmp/p4.out
$BIN -v tests/configs/p4_li.cfg > "$out"
diff -u <(grep_regs < "$out" | grep -E '^(R0=|R1=|R2=|R3=)') tests/expected/p4_li.out && pass "p4_li" || fail "p4_li"

# P5: multi-VM (don’t assert interleave, just final values appear)
out=tests/tmp/p5.out
$BIN -v tests/configs/p5_vm1.cfg -v tests/configs/p5_vm2.cfg > "$out"
grep -q '^R1=2$' "$out" && grep -q '^R2=15$' "$out" && pass "p5_multi_vm end state" || fail "p5_multi_vm end state"

# P6: snapshot save+restore
snap=tests/tmp/vm1-snap.txt
outA=tests/tmp/p6A.out
outB=tests/tmp/p6B.out

$BIN -v tests/configs/p6_snap_source.cfg > "$outA"
[ -f "$snap" ] || fail "p6 snapshot file missing"
$BIN -v tests/configs/p6_snap_restore.cfg -s "$snap" > "$outB"

# Compare key registers from both runs
a=$(grep -E '^(R1=|R2=|R3=)' "$outA" | tr -d '\r')
b=$(grep -E '^(R1=|R2=|R3=)' "$outB" | tr -d '\r')
[ "$a" = "$b" ] && pass "p6_snapshot_restore_state" || fail "p6_snapshot_restore_state"

echo "🎉 All tests passed."
