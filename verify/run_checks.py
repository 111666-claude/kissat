#!/usr/bin/env python3
"""Acceptance driver for the independent SAT model verifier.

Runs two gates and exits non-zero if either fails:

  Gate 1 -- functional correctness / compatibility:
      Every verdict matches the independent clause evaluator's verdict,
      and the solver's own 's'/'v' lines are byte-identical to the
      recorded solver output (the solver itself is not modified).

  Gate 2 -- state lifecycle:
      Bad or incomplete witnesses are REJECTED with no model exposed,
      and a corrected witness verifies independently afterwards.

Fixed samples cover: cross-line assignments, unused variables, zero
satisfying solutions (UNSAT) and multiple satisfying solutions.

Usage:
    python3 verify/run_checks.py [--skip-solver] [--corpus]

  --corpus   additionally sweep every test/cnf formula and compare the
             verdict with the solver exit code and the oracle.
"""

import glob
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import verify_model  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SAMPLES = os.path.join(ROOT, "verify", "samples")
REPORTS = os.path.join(ROOT, "verify", "reports")
KISSAT = os.path.join(ROOT, "build", "kissat")

GATE_FUNCTIONAL = "functional_correctness_and_compatibility"
GATE_LIFECYCLE = "state_lifecycle"


def read_text(path):
    with open(path, "rb") as f:
        return f.read().decode("utf-8", "replace")


def fixture(name):
    return read_text(os.path.join(SAMPLES, name + ".out"))


def solver_output(cnf_path):
    """Run the solver and return stdout, or None if no binary exists."""
    if not os.path.exists(KISSAT):
        return None
    proc = subprocess.run(
        [KISSAT, cnf_path], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return proc.stdout.decode("utf-8", "replace")


def status_and_witness(text):
    """The solver's own 's' and 'v' lines, unchanged, as bytes."""
    lines = [line for line in text.splitlines()
             if verify_model._tagged(line.strip(), "s")
             or verify_model._tagged(line.strip(), "v")]
    return ("\n".join(lines) + "\n").encode("utf-8")


def evaluate_oracle(cnf_text, model):
    """Re-evaluate a model clause by clause with a self-contained
    DIMACS parser and evaluator, sharing no code with verify_model."""
    clauses = []
    current = []
    header_count = None
    for raw in cnf_text.splitlines():
        line = raw.strip()
        if not line or line.startswith("c"):
            continue
        if line.startswith("p"):
            header_count = int(line.split()[3])
            continue
        if line.startswith("%"):
            break
        for tok in line.split():
            lit = int(tok)
            if lit == 0:
                clauses.append(current)
                current = []
            else:
                current.append(lit)
    if header_count is not None and header_count != len(clauses):
        raise AssertionError(
            "oracle parsed %d clauses, header says %d"
            % (len(clauses), header_count))
    falsified = []
    for index, clause in enumerate(clauses, 1):
        if not any(model.get(abs(lit)) == (lit > 0) for lit in clause):
            falsified.append(index)
    return falsified


def coverage_complete(report):
    coverage = report["coverage"]
    assert coverage["clauses_total"] == coverage["clauses_evaluated"], (
        "only %d/%d clauses evaluated"
        % (coverage["clauses_evaluated"], coverage["clauses_total"]))
    assert coverage["clauses_satisfied"] == coverage["clauses_total"], (
        "only %d/%d clauses satisfied"
        % (coverage["clauses_satisfied"], coverage["clauses_total"]))
    assert not coverage["clauses_falsified"], "falsified clauses present"
    assert not coverage["unassigned_used_variables"], (
        "unassigned used variables %r" % coverage["unassigned_used_variables"])
    assert not coverage["conflicting_variables"], "conflicting variables"
    return True


class Results:
    def __init__(self):
        self.rows = []
        self.failures = []
        self.corpus = None

    def check(self, gate, name, condition, detail):
        ok = bool(condition)
        self.rows.append({"gate": gate, "name": name, "ok": ok,
                          "detail": detail})
        if not ok:
            self.failures.append("%s: %s" % (name, detail))
        return ok

    def verify_case(self, gate, name, cnf_name, output_text, expect,
                    extra=None):
        cnf = read_text(os.path.join(SAMPLES, cnf_name + ".cnf"))
        report = verify_model.verify(cnf, output_text)
        try:
            verify_model.write_report(
                report, os.path.join(REPORTS, name + ".json"))
        except ValueError as exc:
            self.check(gate, name, False,
                       "report invariant violated: %s" % exc)
            return report
        ok = report["verdict"] == expect
        detail = "verdict=%s submittable=%s" % (
            report["verdict"], report["submittable"])
        if ok and extra is not None:
            try:
                extra(report)
            except AssertionError as exc:
                ok = False
                detail += "; " + str(exc)
        self.check(gate, name, ok, detail)
        return report


def gate_passed(results, gate):
    return all(row["ok"] for row in results.rows if row["gate"] == gate)


def corpus_sweep():
    """Run every test/cnf formula through solver + verifier and compare
    the verdict against the solver's exit code.  Opt-in via --corpus."""
    cnf_dir = os.path.join(ROOT, "test", "cnf")
    paths = sorted(glob.glob(os.path.join(cnf_dir, "*.cnf")))
    counts = {}
    mismatches = []
    for path in paths:
        proc = subprocess.run(
            [KISSAT, path], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        output = proc.stdout.decode("utf-8", "replace")
        report = verify_model.verify(read_text(path), output)
        expected = ("VERIFIED" if proc.returncode == 10
                    else "NOT_APPLICABLE" if proc.returncode == 20
                    else "REJECTED")
        counts[report["verdict"]] = counts.get(report["verdict"], 0) + 1
        if report["verdict"] != expected:
            mismatches.append({
                "formula": os.path.relpath(path, ROOT),
                "solver_exit": proc.returncode,
                "expected": expected,
                "verdict": report["verdict"],
                "failures": report["failures"],
            })
        if report["verdict"] == "VERIFIED":
            model = {int(v): val
                     for v, val in report.get("model", {}).items()}
            bad = evaluate_oracle(read_text(path), model)
            if bad:
                mismatches.append({
                    "formula": os.path.relpath(path, ROOT),
                    "oracle_falsified": bad,
                })
    return {"formulas": len(paths), "verdicts": counts,
            "mismatches": mismatches}


def main(argv):
    skip_solver = "--skip-solver" in argv
    os.makedirs(REPORTS, exist_ok=True)
    results = Results()
    G1, G2 = GATE_FUNCTIONAL, GATE_LIFECYCLE

    # ------------------------------------------------ Gate 1: fixed samples
    samples = {
        "crossline": "VERIFIED",
        "unused": "VERIFIED",
        "multi": "VERIFIED",
        "unsat": "NOT_APPLICABLE",
    }
    reports = {}
    for name, expect in samples.items():
        extra = coverage_complete if expect == "VERIFIED" else None
        reports[name] = results.verify_case(
            G1, name, name, fixture(name), expect, extra=extra)
        if expect == "VERIFIED":
            model = {int(v): val
                     for v, val in reports[name].get("model", {}).items()}
            oracle_falsified = evaluate_oracle(
                read_text(os.path.join(SAMPLES, name + ".cnf")), model)
            results.check(
                G1, name + "-oracle",
                not oracle_falsified and not reports[name]["failures"],
                "independent re-evaluation falsified %r" % oracle_falsified)

    # Compatibility: rerun the solver; its status and witness must be
    # byte-identical to the recorded fixture.
    for name in samples:
        fresh = None if skip_solver else solver_output(
            os.path.join(SAMPLES, name + ".cnf"))
        if skip_solver:
            results.check(G1, name + "-solver", True, "skipped (--skip-solver)")
        elif fresh is None:
            results.check(G1, name + "-solver", False, "build/kissat missing")
        else:
            same = status_and_witness(fresh) == status_and_witness(
                fixture(name))
            results.check(G1, name + "-solver", same,
                          "solver status/witness unchanged: %s" % same)

    cross = reports["crossline"]
    results.check(
        G1, "crossline-wrap",
        cross["coverage"]["assignment_lines"] > 1,
        "assignment spans %d 'v' lines"
        % cross["coverage"]["assignment_lines"])

    unused = reports["unused"]
    results.check(
        G1, "unused-vars",
        unused["coverage"]["unused_declared_variables"] == [4, 5, 6, 7, 8],
        "declared=%r unused=%r assigned=%d"
        % (unused["formula"]["declared_variables"],
           unused["coverage"]["unused_declared_variables"],
           unused["coverage"]["variables_assigned"]))
    # A legal model may omit variables that occur in no clause.
    results.verify_case(G1, "unused-omitted", "unused", "v -1 2 -3 0\n",
                        "VERIFIED", extra=coverage_complete)
    # Real solver `--partial` output for the same formula.
    results.verify_case(G1, "unused-partial", "unused",
                        fixture("unused-partial"), "VERIFIED",
                        extra=coverage_complete)

    # Multiple satisfying assignments are all accepted.
    for tag, witness in (("multi-a", "v 1 2 0\n"),
                         ("multi-b", "v 1 -2 0\n"),
                         ("multi-c", "v -1 2 0\n")):
        results.verify_case(G1, tag, "multi", witness, "VERIFIED",
                            extra=coverage_complete)

    # Zero satisfying solutions: a witness can never be accepted.
    results.verify_case(G1, "unsat-bogus", "unsat",
                        "s UNSATISFIABLE\nv 1 0\n", "REJECTED")

    # ------------------------------------------------- Gate 2: lifecycle
    bad = results.verify_case(G2, "bad-model", "multi", "v -1 -2 0\n",
                              "REJECTED")
    results.check(
        G2, "bad-model-no-partial",
        "model" not in bad and bad["submittable"] is False,
        "rejected report exposes no model")

    results.verify_case(G2, "partial-model", "multi", "v 1 0\n", "REJECTED")
    results.verify_case(G2, "conflicting-model", "multi", "v 1 -1 2 0\n",
                        "REJECTED")
    results.verify_case(G2, "truncated-model", "multi", "v 1 2\n",
                        "REJECTED")
    results.verify_case(G2, "out-of-range", "multi", "v 1 2 3 0\n",
                        "REJECTED")
    results.verify_case(G2, "garbage-token", "multi", "v 1 x 2 0\n",
                        "REJECTED")
    results.verify_case(G2, "tabs-accepted", "multi", "s SATISFIABLE\n"
                        "v\t1\t2\t0\n", "VERIFIED", extra=coverage_complete)
    results.verify_case(G2, "trailing-literals", "multi", "v 1 2 0 3\n",
                        "REJECTED")
    results.verify_case(G2, "double-terminator", "multi", "v 1 2 0 0\n",
                        "REJECTED")
    results.verify_case(G2, "no-witness", "multi", "s SATISFIABLE\n",
                        "REJECTED")
    results.verify_case(G2, "falsified-clause", "unused", "v 1 2 -3 0\n",
                        "REJECTED")
    results.verify_case(G2, "bad-formula", "malformed", "v 1 2 0\n",
                        "REJECTED")

    # A corrected witness verifies independently after a rejection.
    retry = results.verify_case(G2, "retry-after-reject", "multi",
                                "v 1 -2 0\n", "VERIFIED",
                                extra=coverage_complete)
    results.check(
        G2, "retry-independent",
        retry.get("submittable") is True and "model" in retry,
        "corrected model verified and submittable")

    # ------------------------------------------------- optional corpus sweep
    if "--corpus" in argv:
        results.corpus = corpus_sweep()
        if results.corpus["mismatches"]:
            results.check(
                GATE_FUNCTIONAL, "corpus-sweep", False,
                "%d mismatches across %d formulas"
                % (len(results.corpus["mismatches"]),
                   results.corpus["formulas"]))
        else:
            results.check(
                GATE_FUNCTIONAL, "corpus-sweep", True,
                "%d formulas agree with solver exit codes and oracle"
                % results.corpus["formulas"])

    # ------------------------------------------------------------- summary
    summary = {
        "schema_version": verify_model.SCHEMA_VERSION,
        "oracle": verify_model.ORACLE,
        "samples": sorted(samples),
        "cases": results.rows,
        "corpus_sweep": results.corpus,
        "gates": {
            GATE_FUNCTIONAL: {
                "passed": gate_passed(results, GATE_FUNCTIONAL),
                "checked": sum(1 for r in results.rows
                               if r["gate"] == GATE_FUNCTIONAL),
            },
            GATE_LIFECYCLE: {
                "passed": gate_passed(results, GATE_LIFECYCLE),
                "checked": sum(1 for r in results.rows
                               if r["gate"] == GATE_LIFECYCLE),
            },
        },
        "passed": not results.failures,
        "failures": results.failures,
    }
    verify_model.write_report(summary, os.path.join(REPORTS, "summary.json"))
    write_markdown(summary, os.path.join(REPORTS, "summary.md"))

    for row in results.rows:
        print("%-4s %-24s %s"
              % ("OK" if row["ok"] else "FAIL", row["name"], row["detail"]))
    print()
    print("summary: %s -> %s"
          % ("PASS" if summary["passed"] else "FAIL",
             os.path.join(REPORTS, "summary.json")))
    for failure in results.failures:
        print("  failure:", failure)
    return 0 if summary["passed"] else 1


def _atomic_write(text, path):
    directory = os.path.dirname(os.path.abspath(path))
    fd, tmp = tempfile.mkstemp(prefix=".report-", suffix=".tmp", dir=directory)
    try:
        with os.fdopen(fd, "w") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def write_markdown(summary, path):
    lines = [
        "# SAT model verification report",
        "",
        "* Oracle: `%s`; the solver's status line is echoed, never "
        "trusted." % summary["oracle"],
        "* Fixed samples: %s." % ", ".join(
            "`%s`" % s for s in summary["samples"]),
        "",
        "## Gates",
        "",
        "| Gate | Passed | Checks |",
        "| --- | --- | --- |",
    ]
    for gate, value in summary["gates"].items():
        lines.append("| `%s` | %s | %d |"
                     % (gate, "yes" if value["passed"] else "no",
                        value["checked"]))
    lines += ["", "## Cases", "", "| Case | Result | Detail |",
              "| --- | --- | --- |"]
    for row in summary["cases"]:
        lines.append("| `%s` | %s | %s |"
                     % (row["name"], "PASS" if row["ok"] else "FAIL",
                        row["detail"].replace("|", "\\|")))
    corpus = summary.get("corpus_sweep")
    if corpus:
        lines += ["", "## Corpus sweep", "",
                  "Formulas: %d; verdicts: %s; mismatches: %d."
                  % (corpus["formulas"],
                     ", ".join("`%s`=%d" % item
                               for item in sorted(corpus["verdicts"].items())),
                     len(corpus["mismatches"]))]
        for mismatch in corpus["mismatches"]:
            lines.append("* `%s`: %s" % (mismatch["formula"], mismatch))
    lines += ["", "Overall: **%s**"
              % ("PASS" if summary["passed"] else "FAIL"), ""]
    _atomic_write("\n".join(lines), path)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
