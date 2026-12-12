# SAT model verification

The solver's `s` status and `v` witness lines are consumed as text by
downstream pipelines.  This directory adds a verification layer that
does not modify the solver: the witness is re-checked by an independent
clause evaluator, and only a fully covering model is marked
submittable.

## Oracle

`independent-clause-evaluator` in `verify_model.py`: it parses the CNF,
parses the witness, and evaluates every clause.  The solver's status
line is echoed into the report (`solver_status_claimed`) and compared
with the witness (`status_consistent_with_witness`), but it never
decides the verdict.

A model is accepted (`VERIFIED`, `submittable: true`) only when:

* the witness is present and terminated by `0`,
* every variable that occurs in a clause is assigned,
* no variable is assigned both true and false,
* every clause is satisfied.

Variables declared in the header but absent from all clauses may be
omitted.  Multiple satisfying assignments are all accepted; each is
evaluated on its own.

`UNSATISFIABLE` / `UNKNOWN` with no witness yields `NOT_APPLICABLE`
(`submittable: false`).  Any structural defect (truncated witness,
non-integer token, out-of-range variable, clause count different from
the header, ...) yields `REJECTED`.

## State lifecycle

* A report without a successful verification never carries a `model`
  field.  `write_report` enforces this invariant and refuses to persist
  a violating report.
* Reports are written atomically (temp file, `fsync`, `rename`); a
  crashed run leaves no half-written report.
* The verifier holds no state between calls: a rejected witness does
  not affect the next formula.

## Running

```sh
python3 verify/run_checks.py            # fixed samples
python3 verify/run_checks.py --corpus   # + all test/cnf formulas
python3 verify/verify_model.py --cnf F.cnf --out F.out --report R.json
```

`run_checks.py` exits non-zero if either acceptance gate fails:

1. **Functional correctness and compatibility** — verdicts agree with
   the independent evaluator, and rerunning the solver reproduces the
   recorded `s`/`v` lines byte for byte.
2. **State lifecycle** — bad/incomplete witnesses are rejected without
   exposing a model, and a corrected witness verifies independently.

Reports land in `verify/reports/` (`summary.json` and `summary.md`
are the aggregate view).  The `*.out` files are verbatim solver output;
`crossline` exercises multi-line witnesses (kissat wraps at 77
columns), `unused`/`unused-partial` the unused-variable case, `multi`
several satisfying models, `unsat` zero solutions.

## Exit codes

`verify_model.py`: `0` for `VERIFIED` / `NOT_APPLICABLE`, `1` for
`REJECTED` or a parsing error.
