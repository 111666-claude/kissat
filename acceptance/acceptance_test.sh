#!/bin/bash
# Acceptance gate for structured DIMACS parse diagnostics.
#
# Usage: acceptance_test.sh <baseline-kissat> <fixed-kissat>
#
#  1. Functional compatibility: for legal formulas the SAT/UNSAT status,
#     the exit code and the original human-readable diagnostics are
#     unchanged; the structured fields are cross-checked against an
#     independent character position table.
#  2. Lifecycle: every bad input reports only its first error, repeated
#     runs on the same input produce byte-identical fields, and the next
#     input is processed independently.
set -u

BASELINE="$1"
FIXED="$2"
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$HERE/tmp"
FIX="$HERE/fixtures"
PASS=0
FAIL=0

mkdir -p "$WORK" "$FIX"

ok () { echo "PASS: $1"; PASS=$((PASS + 1)); }
bad () { echo "FAIL: $1"; FAIL=$((FAIL + 1)); }

# run BINARY ARGS... ; sets RC, OUT and ERR
run () {
  local bin="$1"; shift
  "$bin" "$@" > "$WORK/out" 2> "$WORK/err"
  RC=$?
  OUT="$(cat "$WORK/out")"
  ERR="$(cat "$WORK/err")"
}

# diagnostic BINARY ARGS... ; prints only the JSON record
diagnostic () {
  "$@" 2>&1 >/dev/null | grep '^{"type":"parse-error"'
}

json_field () { # JSON FIELD
  printf '%s\n' "$1" | sed -n "s/.*\"$2\":\"\{0,1\}\([^\",}]*\)\"\{0,1\}.*/\1/p"
}

assert_eq () { # DESC EXPECTED ACTUAL
  if [ "$2" = "$3" ]; then ok "$1"; else bad "$1 (expected '$2' got '$3')"; fi
}

check_fixture () { # NAME LINE COLUMN CATEGORY
  local name="$1" eline="$2" ecol="$3" ecat="$4" json
  json="$(diagnostic "$FIXED" "$FIX/$name")"
  if [ -z "$json" ]; then bad "no structured diagnostic for $name"; return; fi
  assert_eq "line ($name)" "$eline" "$(json_field "$json" line)"
  assert_eq "column ($name)" "$ecol" "$(json_field "$json" column)"
  assert_eq "category ($name)" "$ecat" "$(json_field "$json" category)"
  assert_eq "first-error ($name)" "true" "$(json_field "$json" first_error)"
}

#############################################################################
echo "=== gate 1a: legal SAT/UNSAT status, exit code and human output ==="

cp -f "$HERE/../test/cnf/true.cnf"  "$FIX/legal-sat.cnf"
cp -f "$HERE/../test/cnf/unit1.cnf" "$FIX/legal-unsat.cnf"

for sample in legal-sat legal-unsat; do
  case "$sample" in legal-sat) expect=10;; *) expect=20;; esac
  run "$BASELINE" -q "$FIX/$sample.cnf"; brc=$RC; bstdout="$OUT"
  run "$FIXED"    -q "$FIX/$sample.cnf"; frc=$RC; fstdout="$OUT"
  assert_eq "exit code unchanged ($sample)" "$brc" "$frc"
  assert_eq "exit code is $expect ($sample)" "$expect" "$frc"
  assert_eq "status/stdout unchanged ($sample)" "$bstdout" "$fstdout"
  if [ "$sample" = legal-sat ]; then
    printf '%s\n' "$fstdout" | grep -q '^s SATISFIABLE$' \
      && ok "SATISFIABLE status kept" || bad "SATISFIABLE status missing"
    printf '%s\n' "$fstdout" | grep -q '^v ' \
      && ok "witness still printed" || bad "witness missing"
  else
    printf '%s\n' "$fstdout" | grep -q '^s UNSATISFIABLE$' \
      && ok "UNSATISFIABLE status kept" || bad "UNSATISFIABLE status missing"
  fi
  n=$(diagnostic "$FIXED" "$FIX/$sample.cnf" | wc -l)
  assert_eq "legal input emits no parse diagnostic ($sample)" "0" "$n"
done

echo "=== gate 1b: human diagnostics and exit codes stay byte-identical ==="

for sample in "$HERE"/../test/parse/*; do
  [ -f "$sample" ] || continue
  name="$(basename "$sample")"
  run "$BASELINE" "$sample"; brc=$RC; berr="$ERR"
  run "$FIXED" "$sample"; frc=$RC; ferr="$ERR"
  assert_eq "exit code unchanged ($name)" "$brc" "$frc"
  assert_eq "human stderr unchanged ($name)" "$berr" \
    "$(printf '%s' "$ferr" | grep -v '^{"type":"parse-error"')"
done

echo "=== gate 1c: structured fields vs independent position table ==="

# Expected positions below were derived by reading the raw fixture bytes,
# counting bytes within a line (1-based) and new-lines (1-based), never
# from a diagnostic message.
printf 'pcnf 1 1\n0\n'            > "$FIX/bad-header.cnf"
check_fixture bad-header.cnf 1 2 bad-header
printf 'p cnf 1 1 x\n0\n'         > "$FIX/bad-header-tail.cnf"
check_fixture bad-header-tail.cnf 1 11 bad-header
printf 'p cnf 1 1\n1\n'           > "$FIX/missing-zero.cnf"
check_fixture missing-zero.cnf 3 1 missing-trailing-zero
printf 'p cnf 1 1\n  x\n0\n'      > "$FIX/illegal-literal.cnf"
check_fixture illegal-literal.cnf 2 3 invalid-literal
printf 'p cnf 1 1\n-0\n0\n'       > "$FIX/literal-minus-zero.cnf"
check_fixture literal-minus-zero.cnf 2 2 invalid-literal
printf 'p cnf 2 1\n3 0\n'         > "$FIX/var-range.cnf"
check_fixture var-range.cnf 2 1 variable-out-of-range
printf 'p cnf 2 1\n  3 0\n'       > "$FIX/var-range-blanks.cnf"
check_fixture var-range-blanks.cnf 2 3 variable-out-of-range
printf 'p cnf 1 1\n1073741824 0\n' > "$FIX/var-too-large.cnf"
check_fixture var-too-large.cnf 2 10 variable-index-too-large
printf 'p cnf 1 0\n1 0\n'         > "$FIX/too-many.cnf"
check_fixture too-many.cnf 2 3 too-many-clauses
printf 'p cnf 1 1\n1\rx'          > "$FIX/bad-cr.cnf"
check_fixture bad-cr.cnf 2 3 carriage-return-without-newline
: > "$FIX/empty.cnf"
check_fixture empty.cnf 1 1 empty-file

#############################################################################
echo "=== gate 1d: first bad position only, never a later error ==="

printf 'p cnf 1 1 x\nx\n' > "$FIX/first-wins.cnf"
json="$(diagnostic "$FIXED" "$FIX/first-wins.cnf")"
assert_eq "first error line (first-wins)" "1" "$(json_field "$json" line)"
assert_eq "first error column (first-wins)" "11" "$(json_field "$json" column)"
assert_eq "first error category (first-wins)" "bad-header" \
  "$(json_field "$json" category)"
count=$(diagnostic "$FIXED" "$FIX/first-wins.cnf" | wc -l)
assert_eq "exactly one diagnostic record (first-wins)" "1" "$count"

#############################################################################
echo "=== gate 2a: repeated runs are byte-identical ==="

for sample in bad-header bad-cr illegal-literal var-range too-many \
              var-too-large empty; do
  a="$(diagnostic "$FIXED" "$FIX/$sample.cnf")"
  b="$(diagnostic "$FIXED" "$FIX/$sample.cnf")"
  c="$(diagnostic "$FIXED" "$FIX/$sample.cnf")"
  assert_eq "repeat run 1 ($sample)" "$a" "$b"
  assert_eq "repeat run 2 ($sample)" "$a" "$c"
done

#############################################################################
echo "=== gate 2b: a failed input does not pollute the next one ==="

bad_first="$(diagnostic "$FIXED" "$FIX/bad-header.cnf")"
run "$FIXED" -q "$FIX/legal-sat.cnf"; sat_rc=$RC; sat_out="$OUT"
assert_eq "legal input after failure solves SAT" "10" "$sat_rc"
printf '%s\n' "$sat_out" | grep -q '^s SATISFIABLE$' \
  && ok "legal input after failure keeps its status" \
  || bad "status changed after failure"
bad_second="$(diagnostic "$FIXED" "$FIX/bad-header.cnf")"
assert_eq "bad input fields unchanged after a legal run" \
  "$bad_first" "$bad_second"

if compgen -G "$WORK/*.kissat-*" > /dev/null; then
  bad "failed parse left a temporary artifact behind"
else
  ok "no temporary artifact after failed parse"
fi

#############################################################################
echo
TOTAL=$((PASS + FAIL))
echo "results: $PASS/$TOTAL passed, $FAIL failed"
[ "$FAIL" = 0 ]
