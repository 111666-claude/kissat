#!/bin/bash
# Acceptance gate for atomic proof publication.
#
# Usage: acceptance_test.sh <baseline-kissat> <fixed-kissat>
#
#  1. Functional compatibility: a complete run of the fixed binary
#     produces byte-identical proofs and the same solver result/exit
#     code as the pre-fix baseline (binary, ASCII and compressed DRAT).
#  2. Lifecycle: UNKNOWN (conflict limit), cancellation (SIGTERM) and
#     concurrent writers never publish a half/interleaved proof; an
#     existing proof stays intact and a later retry recovers.
set -u

BASELINE="$1"
FIXED="$2"
HERE="$(cd "$(dirname "$0")" && pwd)"
CNF_DIR="$HERE/cnf"
WORK="$HERE/tmp"
PASS=0
FAIL=0

mkdir -p "$CNF_DIR" "$WORK"
rm -f "$WORK"/* 2>/dev/null
cp -f "$HERE/../test/cnf/unit1.cnf" "$CNF_DIR/unsat.cnf"
cp -f "$HERE/../test/cnf/true.cnf" "$CNF_DIR/sat.cnf"
cp -f "$HERE/../test/cnf/add128.cnf" "$CNF_DIR/hard.cnf"
cp -f "$HERE/../test/cnf/prime4294967297.cnf" "$CNF_DIR/slow.cnf"

ok () { echo "PASS: $1"; PASS=$((PASS + 1)); }
bad () { echo "FAIL: $1"; FAIL=$((FAIL + 1)); }

# assert_equal_files DESC EXPECTED ACTUAL
assert_equal_files () {
  if cmp -s "$2" "$3"; then ok "$1"; else bad "$1 (files differ: $2 $3)"; fi
}

assert_exit () { # DESC EXPECTED ACTUAL
  if [ "$2" = "$3" ]; then ok "$1 (exit $3)"; else bad "$1 (expected $2 got $3)"; fi
}

no_temporary_left () { # DIR DESC
  if compgen -G "$1"/*.kissat-tmp-* > /dev/null; then
    bad "$2 (temporary fragment left behind)"
    ls -l "$1"/*.kissat-tmp-*
  else
    ok "$2 (no temporary fragments)"
  fi
}

run () { # BINARY CNF PROOF [extra args...]
  local bin="$1" cnf="$2" proof="$3"; shift 3
  "$bin" -q "$@" "$cnf" "$proof" > "${proof}.out" 2> "${proof}.err"
  echo $?
}

#############################################################################
echo "=== evidence: pre-fix baseline destroys the old proof on UNKNOWN ==="
base_old="$WORK/baseline-old.proof"
"$BASELINE" -q "$CNF_DIR/hard.cnf" "$base_old" > /dev/null 2>&1
base_size=$(stat -c%s "$base_old")
"$BASELINE" -q --conflicts=1 "$CNF_DIR/hard.cnf" "$base_old" > /dev/null 2>&1
base_after=$(stat -c%s "$base_old")
echo "baseline UNKNOWN truncated proof: $base_size -> $base_after bytes"
[ "$base_after" -lt "$base_size" ] && ok "baseline defect reproduced (fixed binary must not do this)" \
  || bad "could not reproduce baseline defect"
rm -f "$base_old"

#############################################################################
echo "=== gate 1: functional compatibility ==="

for mode in binary ascii; do
  extra=(); [ "$mode" = "ascii" ] && extra=(--no-binary)
  for sample in unsat sat; do
    bproof="$WORK/base-$sample-$mode.proof"
    fproof="$WORK/fixed-$sample-$mode.proof"
    brc=$(run "$BASELINE" "$CNF_DIR/$sample.cnf" "$bproof" "${extra[@]}")
    frc=$(run "$FIXED" "$CNF_DIR/$sample.cnf" "$fproof" "${extra[@]}")
    assert_exit "baseline/fixed exit code ($sample, $mode)" "$brc" "$frc"
    assert_equal_files "byte-identical $mode proof ($sample)" "$bproof" "$fproof"
    # Line endings / format must keep their original shape.
    if [ "$mode" = "ascii" ] && [ -s "$fproof" ]; then
      if grep -q $'\r' "$fproof"; then bad "ASCII proof has CR line endings ($sample)"; else ok "ASCII proof keeps LF line endings ($sample)"; fi
      if tail -c1 "$fproof" | od -An -tx1 | grep -q "0a"; then ok "ASCII proof ends with newline ($sample)"; else bad "ASCII proof missing trailing newline ($sample)"; fi
    fi
    no_temporary_left "$WORK" "successful $mode run ($sample)"
  done
done

# Compressed proof: gzip headers embed a run timestamp, so raw bytes
# are not comparable across processes; instead validate the gzip magic
# and compare the decompressed payload against the uncompressed proof.
bproof="$WORK/base-unsat.gz"; fproof="$WORK/fixed-unsat.gz"
brc=$(run "$BASELINE" "$CNF_DIR/unsat.cnf" "$bproof")
frc=$(run "$FIXED" "$CNF_DIR/unsat.cnf" "$fproof")
assert_exit "compressed run exit code" "$brc" "$frc"
magic=$(od -An -tx1 -N2 "$fproof" | tr -d ' ')
[ "$magic" = "1f8b" ] && ok "fixed output is a valid gzip stream" || bad "missing gzip magic (got '$magic')"
gzip -dc "$bproof" > "$WORK/base-unsat.gunzip"
gzip -dc "$fproof" > "$WORK/fixed-unsat.gunzip"
assert_equal_files "gunzipped baseline/fixed payloads match" \
  "$WORK/base-unsat.gunzip" "$WORK/fixed-unsat.gunzip"
assert_equal_files "gunzipped proof matches uncompressed reference" \
  "$WORK/fixed-unsat-binary.proof" "$WORK/fixed-unsat.gunzip"
no_temporary_left "$WORK" "compressed run"

#############################################################################
echo "=== gate 2a: conflict-limited UNKNOWN preserves the old proof ==="

old="$WORK/old-hard.proof"
"$FIXED" -q "$CNF_DIR/hard.cnf" "$old" > /dev/null 2>&1
sha_before_hard=$(sha256sum "$old" | cut -d' ' -f1)
sha_before="$sha_before_hard"
rc=$(run "$FIXED" "$CNF_DIR/hard.cnf" "$old" --conflicts=1)
assert_exit "UNKNOWN run keeps normal UNKNOWN exit code" "0" "$rc"
grep -q "^s UNKNOWN" "$old.out" && ok "status line is UNKNOWN" || bad "status line missing UNKNOWN"
sha_after=$(sha256sum "$old" | cut -d' ' -f1)
[ "$sha_before" = "$sha_after" ] && ok "old proof byte-identical after UNKNOWN" || bad "old proof modified by UNKNOWN run"
no_temporary_left "$WORK" "UNKNOWN run"

# Same again with a tighter limit to exercise a partially written buffer.
rc=$(run "$FIXED" "$CNF_DIR/hard.cnf" "$old" --conflicts=0)
grep -q "^s UNKNOWN" "$old.out" && ok "status UNKNOWN with conflicts=0" || bad "conflicts=0 did not yield UNKNOWN"
sha_after=$(sha256sum "$old" | cut -d' ' -f1)
[ "$sha_before" = "$sha_after" ] && ok "old proof intact after conflicts=0" || bad "old proof modified (conflicts=0)"
no_temporary_left "$WORK" "UNKNOWN run (conflicts=0)"

# UNKNOWN on a fresh target must not create the target at all.
fresh="$WORK/fresh-unknown.proof"; rm -f "$fresh"
run "$FIXED" "$CNF_DIR/hard.cnf" "$fresh" --conflicts=1 > /dev/null 2>&1
[ ! -e "$fresh" ] && ok "no proof published on UNKNOWN without prior file" || bad "UNKNOWN created a proof file"
no_temporary_left "$WORK" "UNKNOWN without prior file"

# Compressed UNKNOWN: no compressed temporary may survive either.
gzold="$WORK/old-hard.gz"; gzfresh="$WORK/fresh-unknown.gz"
"$FIXED" -q "$CNF_DIR/hard.cnf" "$gzold" > /dev/null 2>&1
sha_gz_before=$(sha256sum "$gzold" | cut -d' ' -f1)
rm -f "$gzfresh"
run "$FIXED" "$CNF_DIR/hard.cnf" "$gzfresh" --conflicts=1 > /dev/null 2>&1
[ ! -e "$gzfresh" ] && ok "no compressed proof published on UNKNOWN" || bad "UNKNOWN created a .gz proof"
sha_gz_after=$(sha256sum "$gzold" | cut -d' ' -f1)
[ "$sha_gz_before" = "$sha_gz_after" ] && ok "old compressed proof intact" || bad "old compressed proof modified"
no_temporary_left "$WORK" "compressed UNKNOWN run"

#############################################################################
echo "=== gate 2b: cancellation (SIGTERM) preserves the old proof ==="

cancel_dir="$WORK/cancel1"; mkdir -p "$cancel_dir"; rm -f "$cancel_dir"/*
cancel_old="$cancel_dir/old.proof"
"$FIXED" -q "$CNF_DIR/hard.cnf" "$cancel_old" > /dev/null 2>&1
sha_cancel_before=$(sha256sum "$cancel_old" | cut -d' ' -f1)
"$FIXED" -q "$CNF_DIR/slow.cnf" "$cancel_old" > "$cancel_dir/cancel.out" 2> "$cancel_dir/cancel.err" &
pid=$!
# Wait until THIS run's temporary file exists and is being filled.
for _ in $(seq 1 200); do
  kill -0 "$pid" 2>/dev/null || break
  if compgen -G "$cancel_dir"/*.kissat-tmp-* > /dev/null; then break; fi
  sleep 0.05
done
kill -TERM "$pid"
wait "$pid"; rc=$?
[ "$rc" -gt 128 ] && ok "process terminated by signal (exit $rc)" || bad "unexpected cancellation exit $rc"
sha_after=$(sha256sum "$cancel_old" | cut -d' ' -f1)
[ "$sha_cancel_before" = "$sha_after" ] && ok "old proof byte-identical after SIGTERM" || bad "old proof modified by SIGTERM"
no_temporary_left "$cancel_dir" "SIGTERM cancellation"

# Cancellation against a fresh target leaves neither target nor fragment.
fresh_dir="$WORK/cancel2"; mkdir -p "$fresh_dir"; rm -f "$fresh_dir"/*
fresh_cancel="$fresh_dir/fresh.proof"
"$FIXED" -q "$CNF_DIR/slow.cnf" "$fresh_cancel" > "$fresh_dir/cancel.out" 2> "$fresh_dir/cancel.err" &
pid=$!
for _ in $(seq 1 200); do
  kill -0 "$pid" 2>/dev/null || break
  if compgen -G "$fresh_dir"/*.kissat-tmp-* > /dev/null; then break; fi
  sleep 0.05
done
kill -TERM "$pid"
wait "$pid"; rc=$?
[ "$rc" -gt 128 ] && ok "fresh-target run terminated by signal (exit $rc)" || bad "unexpected exit $rc"
[ ! -e "$fresh_cancel" ] && ok "no proof published after cancellation" || bad "cancellation left a proof file"
no_temporary_left "$fresh_dir" "fresh-target SIGTERM"

#############################################################################
echo "=== gate 2c: concurrent writers never interleave ==="

# Deterministic serial reference for the hard UNSAT sample.
"$FIXED" -q "$CNF_DIR/hard.cnf" "$WORK/serial-hard.proof" > /dev/null 2>&1
p1="$WORK/conc1.proof"; p2="$WORK/conc2.proof"
rm -f "$p1" "$p2"
"$FIXED" -q "$CNF_DIR/hard.cnf" "$p1" > "$WORK/conc1.out" 2> "$WORK/conc1.err" &
pid1=$!
"$FIXED" -q "$CNF_DIR/hard.cnf" "$p2" > "$WORK/conc2.out" 2> "$WORK/conc2.err" &
pid2=$!
wait "$pid1"; rc1=$?
wait "$pid2"; rc2=$?
assert_exit "concurrent writer 1 exits UNSAT" "20" "$rc1"
assert_exit "concurrent writer 2 exits UNSAT" "20" "$rc2"
assert_equal_files "concurrent proof 1 equals serial reference" "$WORK/serial-hard.proof" "$p1"
assert_equal_files "concurrent proof 2 equals serial reference" "$WORK/serial-hard.proof" "$p2"
no_temporary_left "$WORK" "concurrent runs"

# Two processes racing for the SAME target path: each keeps a private
# temporary; rename is atomic so the surviving file is always one whole
# proof, never a mix of both.
shared="$WORK/shared.proof"; rm -f "$shared"
"$FIXED" -q "$CNF_DIR/hard.cnf" "$shared" > "$WORK/shared1.out" 2> "$WORK/shared1.err" &
pid1=$!
"$FIXED" -q "$CNF_DIR/hard.cnf" "$shared" > "$WORK/shared2.out" 2> "$WORK/shared2.err" &
pid2=$!
wait "$pid1"; rc1=$?
wait "$pid2"; rc2=$?
[ "$rc1" = "20" ] && [ "$rc2" = "20" ] && ok "both same-path writers finished" || bad "same-path writer failed ($rc1,$rc2)"
# The shared file must be byte-identical to a clean serial run.
"$FIXED" -q "$CNF_DIR/hard.cnf" "$WORK/serial-shared.proof" > /dev/null 2>&1
assert_equal_files "shared target contains one complete proof" "$WORK/serial-shared.proof" "$shared"
no_temporary_left "$WORK" "same-path concurrent runs"

#############################################################################
echo "=== gate 2d: retry after failure publishes exactly one proof ==="

run "$FIXED" "$CNF_DIR/hard.cnf" "$old" --conflicts=1 > /dev/null 2>&1
grep -q "^s UNKNOWN" "$old.out" && ok "retry setup: first attempt UNKNOWN" || bad "retry setup failed"
sha_after=$(sha256sum "$old" | cut -d' ' -f1)
[ "$sha_before_hard" = "$sha_after" ] && ok "old proof still intact before retry" || bad "old proof changed before retry"
rc=$(run "$FIXED" "$CNF_DIR/hard.cnf" "$old")
assert_exit "retry succeeds with UNSAT" "20" "$rc"
"$FIXED" -q "$CNF_DIR/hard.cnf" "$WORK/retry-ref.proof" > /dev/null 2>&1
assert_equal_files "retry publishes one complete reference proof" "$WORK/retry-ref.proof" "$old"
no_temporary_left "$WORK" "retry run"
# Exactly one visible proof file at the target name.
count=$(find "$WORK" -maxdepth 1 -name 'old-hard.proof*' ! -name '*.out' ! -name '*.err' | wc -l)
[ "$count" = "1" ] && ok "exactly one proof file after retry" || bad "unexpected proof file count $count"

#############################################################################
echo
TOTAL=$((PASS + FAIL))
echo "results: $PASS/$TOTAL passed, $FAIL failed"
[ "$FAIL" = 0 ]
