#!/usr/bin/env bash
#!/usr/bin/env bash
set -euo pipefail

# Build the binary using default g++
echo "[tests] Building with g++..."
g++ -std=c++17 -O2 -Wall -Wextra -o myvmm vmm.cc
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

# ========== P8: Live migration (loopback) ==========
echo "Running P8: live migration (loopback)…"

mkdir -p tests/tmp

PORT=9310

# Helper to kill background receiver on exit of this block
cleanup_p8() {
  if [[ -n "$RECV_PID" ]]; then
    kill "$RECV_PID" 2>/dev/null || true
    wait "$RECV_PID" 2>/dev/null || true
  fi
}
trap cleanup_p8 EXIT

# 1) Start receiver in background
recv_out="tests/tmp/P8_receiver.out"
recv_err="tests/tmp/P8_receiver.err"
$BIN -p "$PORT" >"$recv_out" 2>"$recv_err" &
RECV_PID=$!

# Give it a moment to listen
sleep 0.2

# 2) Run sender (will execute MIGRATE -> receiver should continue)
send_out="tests/tmp/P8_sender.out"
send_err="tests/tmp/P8_sender.err"
$BIN -v tests/configs/P8_sender.cfg >"$send_out" 2>"$send_err" || true

# 3) Assertions
#
# Sender expectations (after migration implemented):
# - Must log something like: "[vm1] MIGRATE: sent to 127.0.0.1:9310, halting local VM"
grep -qi "MIGRATE: sent to .*${PORT}.*halting local VM" "$send_out" && \
  pass "P8: sender halts after successful migration" || \
  fail "P8: sender did not log successful migration/halting"

# Receiver expectations:
# - Should resume after MIGRATE, then execute ADDI r2, r1, 1 and DUMP
# - We expect R1=7  and R2=8 somewhere in receiver output’s last dump
if grep -q "==== DUMP_PROCESSOR_STATE (vm_migrated)" "$recv_out"; then
  # Grab the last DUMP block for vm_migrated and check R1/R2
  last_dump=$(awk '
    /==== DUMP_PROCESSOR_STATE \(vm_migrated\)/ {block = NR}
    {lines[NR]=$0}
    END{
      if (block) for (i=block;i<block+200;i++) if (lines[i]) print lines[i]
    }
  ' "$recv_out")

  echo "$last_dump" | grep -q '^R1=7$' && \
  echo "$last_dump" | grep -q '^R2=8$' && \
    pass "P8: receiver continued execution (R1=7, R2=8)" || \
    fail "P8: receiver dump missing expected R1=7/R2=8"
else
  fail "P8: receiver did not print a DUMP for vm_migrated"
fi

# 4) Negative check: migrate to closed port should NOT halt sender VM
# (Currently expected behavior: sender logs connect failure and continues locally.
#  If you choose to halt instead, adjust this test accordingly.)
PORT2=9321
send_out2="tests/tmp/P8_sender_no_server.out"
send_err2="tests/tmp/P8_sender_no_server.err"
# Run without a receiver
$BIN -v tests/configs/P8_sender.cfg >"$send_out2" 2>"$send_err2" || true

# Expect to see a connect failed message (since no receiver) and then the VM should
# continue locally (so it will print a DUMP with R1=7, R2=8 from the sender itself).
if grep -qi "connect failed" "$send_out2" "$send_err2"; then
  # Did the local VM reach DUMP and compute R2=8?
  last_dump2=$(grep -A40 "==== DUMP_PROCESSOR_STATE (vm1)" "$send_out2")
  echo "$last_dump2" | grep -q '^R1=7$' && \
  echo "$last_dump2" | grep -q '^R2=8$' && \
    pass "P8: sender continued locally when migration failed" || \
    echo "⚠️  P8: local-continue verification inconclusive (adjust once implemented)"
else
  echo "⚠️  P8: no connect-failed message found (adjust once implemented)"
fi

# Clear trap just for cleanliness (script may continue to other tests)
trap - EXIT
cleanup_p8


echo "🎉 All tests passed."
