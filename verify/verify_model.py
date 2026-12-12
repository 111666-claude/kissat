#!/usr/bin/env python3
"""Independent SAT model verifier.

The only oracle is an independent clause evaluator: parse the CNF,
parse the (possibly multi-line) witness assignment, evaluate every
clause.  The solver's own status line is echoed into the report but
never trusted as proof of satisfiability.

Acceptance rules:
  * A model is accepted only if every clause is satisfied and no
    variable is assigned both true and false.
  * Variables that occur in clauses must all be assigned.  Declared
    variables that do not occur in any clause may be omitted.
  * Multiple satisfying assignments are legal; each one is evaluated
    independently.

Lifecycle guarantees:
  * A REJECTED or NOT_APPLICABLE report never carries a ``model``
    field.  Only a fully verified model is exposed.
  * The report is written atomically (temp file + fsync + rename), so
    a crashed run never leaves a half-written report behind.
  * The verifier is stateless: after a rejection the next legal
    formula can be verified independently.

Usage:
    python3 verify_model.py --cnf CNF --out OUT --report REPORT.json
    python3 verify_model.py --cnf CNF [--out OUT]

Exit status: 0 = VERIFIED / NOT_APPLICABLE, 1 = REJECTED / error.
"""

import hashlib
import json
import os
import sys
import tempfile

ORACLE = "independent-clause-evaluator"
SCHEMA_VERSION = 1
KNOWN_STATUSES = frozenset(("SATISFIABLE", "UNSATISFIABLE", "UNKNOWN"))


# ---------------------------------------------------------------- DIMACS CNF

def _parse_cnf(text):
    """Parse DIMACS CNF text -> (declared_vars, declared_clauses, clauses).

    Handles comments, clauses spanning multiple lines, 0-terminated
    clauses and the legacy '%' trailer.  Structural defects raise
    ValueError instead of silently producing a shorter formula.
    """
    declared_vars = None
    declared_clauses = None
    clauses = []
    current = []
    saw_header = False
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("c"):
            continue
        if line.startswith("p"):
            if saw_header:
                raise ValueError(
                    "duplicate 'p cnf' header at line %d" % lineno)
            parts = line.split()
            if len(parts) < 4 or parts[1] != "cnf":
                raise ValueError(
                    "malformed 'p cnf' header at line %d: %r"
                    % (lineno, line))
            try:
                declared_vars = int(parts[2])
                declared_clauses = int(parts[3])
            except ValueError:
                raise ValueError(
                    "non-integer count in 'p cnf' header at line %d"
                    % lineno)
            if declared_vars < 0 or declared_clauses < 0:
                raise ValueError(
                    "negative count in 'p cnf' header at line %d" % lineno)
            saw_header = True
            continue
        if line.startswith("%"):
            break
        for tok in line.split():
            try:
                lit = int(tok)
            except ValueError:
                raise ValueError(
                    "non-integer literal %r at line %d" % (tok, lineno))
            if lit == 0:
                clauses.append(current)
                current = []
            else:
                current.append(lit)
    if current:
        raise ValueError("unterminated final clause (missing terminating '0')")
    if not saw_header:
        raise ValueError("missing 'p cnf' header")
    return declared_vars, declared_clauses, clauses


def parse_cnf(text):
    """Backwards-compatible wrapper returning the parsed 3-tuple."""
    return _parse_cnf(text)


# --------------------------------------------------------------------- model

def _is_int_token(tok):
    digits = tok[1:] if tok[:1] in "+-" else tok
    return bool(digits) and digits.isdigit()


def _tagged(line, tag):
    """True if the line starts with a DIMACS status/witness tag."""
    return line[:1] == tag and (len(line) == 1 or line[1].isspace())


def _parse_model(text, declared_vars):
    """Parse solver output into a detailed model description.

    Handles assignments spread over several 'v' lines (kissat wraps at
    77 columns) and any whitespace after the tag.  Non-integer tokens,
    literals after the terminating '0', duplicate terminators and
    unrecognized lines are structural defects: they must not be
    silently skipped.
    """
    statuses = []
    lits = []
    problems = []
    witness_present = False
    assignment_lines = 0
    terminated = False

    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("c"):
            continue
        if _tagged(line, "s"):
            parts = line.split()
            if len(parts) < 2:
                problems.append(
                    "malformed status line at line %d: %r" % (lineno, line))
            else:
                statuses.append(parts[1])
            continue
        if _tagged(line, "v"):
            witness_present = True
            assignment_lines += 1
            tokens = line[1:].split()
        elif all(_is_int_token(tok) for tok in line.split()):
            # Bare integer lines: the 'v' prefix is optional in some
            # hand-written witnesses.
            witness_present = True
            assignment_lines += 1
            tokens = line.split()
        else:
            problems.append(
                "unrecognized output line %d: %r" % (lineno, line))
            continue
        for tok in tokens:
            try:
                lit = int(tok)
            except ValueError:
                problems.append(
                    "non-integer witness token %r at line %d"
                    % (tok, lineno))
                continue
            if lit == 0:
                if terminated:
                    problems.append(
                        "witness contains more than one terminating '0'")
                terminated = True
            else:
                if terminated:
                    problems.append(
                        "witness literal %d appears after the terminating '0'"
                        % lit)
                lits.append(lit)

    if len(statuses) > 1:
        problems.append(
            "multiple status lines (%s)" % ", ".join(statuses))
    status = statuses[0] if statuses else None

    if witness_present and not terminated:
        problems.append("model not terminated by '0' (truncated model)")

    model = {}
    conflicting = set()
    for lit in lits:
        var = abs(lit)
        value = lit > 0
        if var in model and model[var] != value:
            conflicting.add(var)
        model[var] = value

    out_of_range = []
    if declared_vars is not None:
        out_of_range = sorted(v for v in model if v > declared_vars)
    if conflicting:
        problems.append(
            "conflicting assignment: variables %s assigned both true and false"
            % sorted(conflicting))
    if out_of_range:
        problems.append(
            "variables %s exceed declared variable count %d"
            % (out_of_range, declared_vars))

    return {
        "status": status,
        "statuses": statuses,
        "model": model,
        "problems": problems,
        "witness_present": witness_present,
        "assignment_lines": assignment_lines,
        "terminated": terminated,
        "conflicting_variables": sorted(conflicting),
        "out_of_range_variables": out_of_range,
    }


def parse_model(text, declared_vars):
    """Backwards-compatible wrapper returning (status, model, problems)."""
    parsed = _parse_model(text, declared_vars)
    return parsed["status"], parsed["model"], parsed["problems"]


# ------------------------------------------------------------------ verifier

def _empty_coverage():
    return {
        "variables_declared": None,
        "variables_used_in_clauses": 0,
        "variables_assigned": 0,
        "unassigned_used_variables": [],
        "unused_declared_variables": [],
        "conflicting_variables": [],
        "out_of_range_variables": [],
        "assignment_lines": 0,
        "model_terminated": False,
        "clauses_total": 0,
        "clauses_evaluated": 0,
        "clauses_satisfied": 0,
        "clauses_falsified": [],
    }


def _output_digest(proof_text):
    return hashlib.sha256(proof_text.encode("utf-8", "replace")).hexdigest()


def _missing_model_report(proof_text, exc):
    """Minimal rejected report for a CNF that could not be parsed."""
    parsed = _parse_model(proof_text, None)
    return {
        "schema_version": SCHEMA_VERSION,
        "oracle": ORACLE,
        "solver_status_claimed": parsed["status"],
        "status_consistent_with_witness": None,
        "solver_output": {
            "sha256": _output_digest(proof_text),
            "status_lines": len(parsed["statuses"]),
            "assignment_lines": parsed["assignment_lines"],
            "witness_present": parsed["witness_present"],
            "terminated": parsed["terminated"],
        },
        "formula": {
            "declared_variables": None,
            "declared_clauses": None,
            "parsed_clauses": None,
            "max_variable_in_clauses": None,
            "clauses_match_header": False,
        },
        "coverage": _empty_coverage(),
        "clauses": [],
        "failures": ["formula error: %s" % exc],
        "warnings": [],
        "verdict": "REJECTED",
        "submittable": False,
    }


def verify(cnf_text, proof_text=None):
    """Verify a claimed model against a CNF with an independent clause
    evaluator.  Returns the report dict; nothing is written here."""
    proof_text = proof_text or ""
    try:
        declared_vars, declared_clauses, clauses = _parse_cnf(cnf_text)
    except ValueError as exc:
        return _missing_model_report(proof_text, exc)

    parsed = _parse_model(proof_text, declared_vars)
    status = parsed["status"]
    model = parsed["model"]
    witness_present = parsed["witness_present"]

    used_vars = sorted({abs(lit) for clause in clauses for lit in clause})
    max_variable = used_vars[-1] if used_vars else 0
    used_set = set(used_vars)

    formula_problems = []
    if max_variable > declared_vars:
        formula_problems.append(
            "formula uses variable %d but header declares only %d"
            % (max_variable, declared_vars))
    if len(clauses) != declared_clauses:
        formula_problems.append(
            "parsed %d clauses but header declares %d"
            % (len(clauses), declared_clauses))

    assigned = sorted(model)
    unassigned_used = [v for v in used_vars if v not in model]
    unused_declared = [v for v in range(1, declared_vars + 1)
                       if v not in used_set]

    # ------------------------------------------------------ clause evaluation
    evaluated = (not formula_problems and not parsed["problems"]
                 and witness_present)
    clause_results = []
    for index, clause in enumerate(clauses, 1):
        if evaluated:
            satisfied_by = None
            for lit in clause:
                var = abs(lit)
                if var in model and model[var] == (lit > 0):
                    satisfied_by = var
                    break
            clause_results.append({
                "index": index,
                "literals": list(clause),
                "satisfied": satisfied_by is not None,
                "satisfied_by": satisfied_by,
            })
        else:
            clause_results.append({
                "index": index,
                "literals": list(clause),
                "satisfied": None,
                "satisfied_by": None,
            })

    satisfied = sum(1 for c in clause_results if c["satisfied"] is True)
    falsified = [c["index"] for c in clause_results
                 if c["satisfied"] is False]

    # ------------------------------------------------------------- status echo
    warnings = []
    if status is None:
        status_consistent = None
        if witness_present:
            warnings.append(
                "no solver status line; verdict relies solely on the "
                "independent clause evaluator")
    elif status not in KNOWN_STATUSES:
        status_consistent = None
        warnings.append("unrecognized solver status %r" % status)
    elif witness_present:
        status_consistent = (status == "SATISFIABLE")
        if not status_consistent:
            warnings.append(
                "solver status %r contradicts a provided witness; verdict "
                "relies solely on the independent clause evaluator"
                % status)
    else:
        status_consistent = status in ("UNSATISFIABLE", "UNKNOWN")

    # ----------------------------------------------------------------- verdict
    failures = list(formula_problems) + list(parsed["problems"])
    if formula_problems or parsed["problems"]:
        verdict = "REJECTED"
    elif not witness_present:
        if status in ("UNSATISFIABLE", "UNKNOWN"):
            verdict = "NOT_APPLICABLE"
            failures.append(
                "status '%s' claimed: no model to verify; independent clause "
                "evaluation is not applicable" % status)
        else:
            verdict = "REJECTED"
            failures.append("no model found in solver output")
    elif unassigned_used:
        verdict = "REJECTED"
        failures.append(
            "partial model: variables %s occur in clauses but are unassigned"
            % unassigned_used)
    elif falsified:
        verdict = "REJECTED"
        failures.append(
            "clauses %s not satisfied by the model" % falsified)
    else:
        verdict = "VERIFIED"

    report = {
        "schema_version": SCHEMA_VERSION,
        "oracle": ORACLE,
        "solver_status_claimed": status,
        "status_consistent_with_witness": status_consistent,
        "solver_output": {
            "sha256": _output_digest(proof_text),
            "status_lines": len(parsed["statuses"]),
            "assignment_lines": parsed["assignment_lines"],
            "witness_present": witness_present,
            "terminated": parsed["terminated"],
        },
        "formula": {
            "declared_variables": declared_vars,
            "declared_clauses": declared_clauses,
            "parsed_clauses": len(clauses),
            "max_variable_in_clauses": max_variable,
            "clauses_match_header": len(clauses) == declared_clauses,
        },
        "coverage": {
            "variables_declared": declared_vars,
            "variables_used_in_clauses": len(used_vars),
            "variables_assigned": len(assigned),
            "unassigned_used_variables": unassigned_used,
            "unused_declared_variables": unused_declared,
            "conflicting_variables": parsed["conflicting_variables"],
            "out_of_range_variables": parsed["out_of_range_variables"],
            "assignment_lines": parsed["assignment_lines"],
            "model_terminated": parsed["terminated"],
            "clauses_total": len(clauses),
            "clauses_evaluated": len(clause_results) if evaluated else 0,
            "clauses_satisfied": satisfied,
            "clauses_falsified": falsified,
        },
        "clauses": clause_results,
        "failures": failures,
        "warnings": warnings,
        "verdict": verdict,
        "submittable": verdict == "VERIFIED",
    }

    if verdict == "VERIFIED":
        # Only a fully verified report may carry the model.
        report["model"] = {str(v): model[v] for v in assigned}
    else:
        report.pop("model", None)
    return report


def _check_report_invariants(report):
    """Refuse to persist a report that would leak a partial model."""
    if "verdict" not in report:
        # Aggregate summaries carry no model and no verdict.
        if "model" in report:
            raise ValueError("report without verdict must not carry a model")
        return
    verdict = report["verdict"]
    if verdict == "VERIFIED":
        if report.get("submittable") is not True:
            raise ValueError("VERIFIED report must be submittable")
        if "model" not in report:
            raise ValueError("VERIFIED report must carry the verified model")
        if report.get("failures"):
            raise ValueError("VERIFIED report must not list failures")
    else:
        if report.get("submittable") is not False:
            raise ValueError("%s report must not be submittable" % verdict)
        if "model" in report:
            raise ValueError("%s report must not expose a model" % verdict)


def write_report(report, path):
    """Validate and atomically write a report: never leave half a report."""
    _check_report_invariants(report)
    directory = os.path.dirname(os.path.abspath(path))
    fd, tmp = tempfile.mkstemp(prefix=".report-", suffix=".tmp", dir=directory)
    try:
        with os.fdopen(fd, "w") as f:
            json.dump(report, f, indent=2, sort_keys=True)
            f.write("\n")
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


def main(argv):
    import argparse
    parser = argparse.ArgumentParser(
        description="Independent SAT model verifier (clause evaluator)")
    parser.add_argument("--cnf", required=True, help="input CNF (DIMACS)")
    parser.add_argument("--out", default=None,
                        help="solver output / claimed model text")
    parser.add_argument("--report", default=None, help="report JSON path")
    args = parser.parse_args(argv)

    with open(args.cnf, "rb") as f:
        cnf_text = f.read().decode("utf-8", "replace")

    proof_text = ""
    if args.out:
        with open(args.out, "rb") as f:
            proof_text = f.read().decode("utf-8", "replace")

    try:
        report = verify(cnf_text, proof_text)
    except Exception as exc:  # unexpected failure -> REJECTED, no model
        report = {
            "schema_version": SCHEMA_VERSION,
            "oracle": ORACLE,
            "verdict": "REJECTED",
            "submittable": False,
            "failures": ["verification error: %s" % exc],
            "warnings": [],
        }

    if args.report:
        write_report(report, args.report)
    else:
        print(json.dumps(report, indent=2, sort_keys=True))

    return 0 if report["verdict"] in ("VERIFIED", "NOT_APPLICABLE") else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
