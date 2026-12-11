#!/usr/bin/env python3
"""
Acceptance gate for the atomic DIMACS rewrite (`kissat -o <target>`).

The scenario mirrors the task specification exactly:

  * fixed SAT/UNSAT/empty-clause samples are used;
  * the complete previous ("old generation") formula is saved as a snapshot
    before every rewrite;
  * success, cancellation (SIGTERM while the temporary generation is open)
    and unwritable-target cases are executed;
  * every successful output is read back with the SAME DIMACS parser
    (the kissat binary itself) and must keep the SAT/UNSAT status and exit
    code of the original solve;
  * a concurrent reader only ever observes the complete old generation or
    a complete new generation;
  * failed/cancelled rewrites leave the old snapshot complete and do not
    leave half clauses or visible temporary fragments;
  * after the unwritable condition is repaired the rewrite is retried from
    the preserved old snapshot and succeeds.

The script is stdlib-only and exits non-zero if any gate fails.  It is safe
to run repeatedly; all work happens in a fresh temporary directory.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# ---------------------------------------------------------------------------
# Fixed samples.  The UNSAT sample is the complementary-unit contradiction;
# the empty sample is the empty clause.  Both are solved purely by root
# propagation, which is precisely the class of inputs where the old
# non-atomic writer used to emit a formula that read back as SAT.
# ---------------------------------------------------------------------------

SAT_SAMPLE = """\
c fixed SAT sample (atomic rewrite gate)
p cnf 3 3
1 2 0
1 -2 0
-1 3 0
"""

UNSAT_SAMPLE = """\
c fixed UNSAT sample: complementary unit clauses
p cnf 1 2
1 0
-1 0
"""

EMPTY_SAMPLE = """\
c fixed UNSAT sample: empty clause
p cnf 0 1
0
"""

# A complete, self-contained previous generation already sitting at the
# target path before the rewrite.  Its bytes are the "old snapshot".
OLD_GENERATION = """\
c previous complete DIMACS generation (old snapshot)
p cnf 2 2
-1 2 0
1 -2 0
"""

TEMP_NAME_RE = re.compile(r"^\..+\.[A-Za-z0-9]{6}$")
JUNK_SUFFIXES = (".tmp", ".part", ".temp", ".swp", "~", ".orig", ".bak")


class GateFailure(Exception):
    pass


class Gate:
    def __init__(self, kissat: Path, keep: bool, big_n: int):
        self.kissat = kissat
        self.keep = keep
        self.big_n = big_n
        self.root = Path(tempfile.mkdtemp(prefix="uid423-atomic-gate-"))
        self.passed = 0
        self.failures: list[str] = []

    # -- reporting ---------------------------------------------------------

    def check(self, name: str, condition: bool, detail: str = "") -> None:
        if condition:
            self.passed += 1
            print(f"  PASS  {name}")
        else:
            self.failures.append(f"{name}: {detail}")
            print(f"  FAIL  {name} -- {detail}")

    def section(self, title: str) -> None:
        print(f"\n=== {title} ===")

    def cleanup(self) -> None:
        if self.keep:
            print(f"\nKeeping work directory: {self.root}")
            return

        def onerror(func, path, exc_info):  # noqa: ANN001
            try:
                os.chmod(path, 0o700)
                func(path)
            except OSError:
                pass

        shutil.rmtree(self.root, onerror=onerror)

    # -- helpers -----------------------------------------------------------

    def run_kissat(self, *args: str, timeout: float = 180.0,
                   stdout=None, stderr=None) -> subprocess.CompletedProcess:
        cmd = [str(self.kissat), *args]
        return subprocess.run(
            cmd,
            stdout=stdout if stdout is not None else subprocess.PIPE,
            stderr=stderr if stderr is not None else subprocess.PIPE,
            timeout=timeout,
            check=False,
        )

    @staticmethod
    def sha256(data: bytes) -> str:
        return hashlib.sha256(data).hexdigest()

    @staticmethod
    def validate_dimacs(data: bytes) -> tuple[int, int, int]:
        """Independent streaming DIMACS well-formedness check.

        Returns (header_vars, header_clauses, parsed_clauses).  Raises
        ValueError when the bytes are not a complete, consistent DIMACS.
        """
        text = data.decode("ascii")
        header = None
        header_vars = header_clauses = -1
        clause_count = 0
        in_clause = False
        for raw_line in text.splitlines():
            line = raw_line.strip()
            if not line or line.startswith("c"):
                continue
            tokens = line.split()
            if header is None:
                if tokens[0] != "p" or len(tokens) < 3 or tokens[1] != "cnf":
                    raise ValueError(f"bad header line: {raw_line!r}")
                header_vars = int(tokens[2])
                header_clauses = int(tokens[3])
                header = True
                continue
            for token in tokens:
                lit = int(token)
                if lit == 0:
                    clause_count += 1
                    in_clause = False
                else:
                    if abs(lit) > header_vars:
                        raise ValueError(f"literal {lit} out of range")
                    in_clause = True
        if in_clause:
            raise ValueError("last clause missing terminating zero")
        if clause_count != header_clauses:
            raise ValueError(
                f"header declares {header_clauses} clauses but body has "
                f"{clause_count}"
            )
        return header_vars, header_clauses, clause_count

    def complete_dimacs(self, data: bytes) -> bool:
        try:
            self.validate_dimacs(data)
            return True
        except (ValueError, UnicodeDecodeError):
            return False

    @staticmethod
    def temp_fragments(directory: Path) -> list[str]:
        leftovers = []
        for entry in directory.iterdir():
            name = entry.name
            if TEMP_NAME_RE.match(name) or name.endswith(JUNK_SUFFIXES):
                leftovers.append(name)
        return sorted(leftovers)

    def assert_no_fragments(self, directory: Path, label: str) -> None:
        leftovers = self.temp_fragments(directory)
        self.check(f"{label}: no temporary fragments", not leftovers,
                   f"leftover entries: {leftovers}")

    def readback_status(self, cnf: Path, expected_rc: int,
                       status: str) -> None:
        rb = self.run_kissat("-q", str(cnf))
        out = rb.stdout.decode("ascii", errors="replace")
        self.check(f"readback of {cnf.name} exits {expected_rc}",
                   rb.returncode == expected_rc,
                   f"got rc={rb.returncode} stderr="
                   f"{rb.stderr.decode('ascii', 'replace')[:400]}")
        self.check(f"readback of {cnf.name} reports {status}",
                   f"s {status}" in out, f"stdout={out[:200]!r}")

    def write_fixed_samples(self, directory: Path) -> dict[str, Path]:
        directory.mkdir(parents=True, exist_ok=True)
        samples = {}
        for name, content in (("sat.cnf", SAT_SAMPLE),
                              ("unsat.cnf", UNSAT_SAMPLE),
                              ("empty.cnf", EMPTY_SAMPLE)):
            path = directory / name
            path.write_text(content)
            samples[name] = path
        return samples

    def snapshot_old_generation(self, target: Path) -> bytes:
        """Write the complete old formula to 'target' and keep a copy of
        the saved old snapshot in a central directory outside every
        scenario's working directory (important when the target directory
        is later made read-only)."""
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(OLD_GENERATION)
        old_bytes = target.read_bytes()
        snapshot_dir = self.root / "old-snapshots"
        snapshot_dir.mkdir(exist_ok=True)
        safe_name = str(target).replace(os.sep, "_").replace(":", "_")
        (snapshot_dir / f"{safe_name}.old.cnf").write_bytes(old_bytes)
        return old_bytes

    # -- scenarios ---------------------------------------------------------

    def scenario_success(self) -> None:
        self.section("1. success: fixed samples, atomic output, same-parser "
                     "readback")
        d = self.root / "success"
        samples = self.write_fixed_samples(d)

        cases = [
            ("sat.cnf", 10, "SATISFIABLE"),
            ("unsat.cnf", 20, "UNSATISFIABLE"),
            ("empty.cnf", 20, "UNSATISFIABLE"),
        ]
        for sample_name, expected_rc, status in cases:
            case_dir = d / sample_name.replace(".cnf", "")
            case_dir.mkdir()
            target = case_dir / "target.cnf"
            old_bytes = self.snapshot_old_generation(target)
            old_sha = self.sha256(old_bytes)

            proc = self.run_kissat("-q", str(samples[sample_name]),
                                   "-o", str(target))
            err = proc.stderr.decode("ascii", "replace")
            self.check(f"{sample_name}: rewrite exits {expected_rc}",
                       proc.returncode == expected_rc,
                       f"rc={proc.returncode} stderr={err[:500]}")

            self.check(f"{sample_name}: target exists", target.exists())
            new_bytes = target.read_bytes() if target.exists() else b""
            self.check(f"{sample_name}: new generation differs from old "
                       f"snapshot ({old_sha[:12]})",
                       bool(new_bytes) and new_bytes != old_bytes,
                       "target still equals the old generation")

            try:
                v, c, n = self.validate_dimacs(new_bytes)
                self.check(f"{sample_name}: output is complete consistent "
                           f"DIMACS (p cnf {v} {c}, {n} clauses)", True)
            except ValueError as exc:
                self.check(f"{sample_name}: output is complete consistent "
                           f"DIMACS", False, str(exc))

            self.readback_status(target, expected_rc, status)
            self.assert_no_fragments(case_dir, sample_name)

        # In-place rewrite: the same path is input and -o target.  The
        # parser has closed the input before the atomic rename, so this is
        # the direct "rewrite the DIMACS file itself" case.
        ip = d / "inplace"
        ip.mkdir()
        same = ip / "same.cnf"
        same.write_text(SAT_SAMPLE)
        old_bytes = same.read_bytes()
        proc = self.run_kissat("-q", str(same), "-o", str(same))
        self.check("in-place rewrite exits 10", proc.returncode == 10,
                   proc.stderr.decode("ascii", "replace")[:500])
        self.check("in-place target changed", same.read_bytes() != old_bytes)
        try:
            self.validate_dimacs(same.read_bytes())
            ok = True
        except ValueError as exc:
            ok = False
            print(f"    validator: {exc}")
        self.check("in-place output is consistent DIMACS", ok)
        self.readback_status(same, 10, "SATISFIABLE")
        self.assert_no_fragments(ip, "in-place")

    def generate_big_formula(self, path: Path, n: int, sat: bool = True) -> None:
        """Generate the big-AND encoding used to widen the write window."""
        with path.open("w") as f:
            if sat:
                f.write(f"p cnf {n} {n}\n")
                chunk: list[str] = []
                for i in range(2, n + 1):
                    chunk.append(f"-1 {i} 0\n")
                    if len(chunk) >= 20000:
                        f.write("".join(chunk))
                        chunk.clear()
                if chunk:
                    f.write("".join(chunk))
                f.write("1 ")
                chunk = []
                for i in range(2, n + 1):
                    chunk.append(f"-{i} ")
                    if len(chunk) >= 20000:
                        f.write("".join(chunk))
                        chunk.clear()
                if chunk:
                    f.write("".join(chunk))
                f.write("0\n")
            else:
                f.write(f"p cnf {n} {2 * n}\n")
                for sign in (1, -1):
                    for i in range(2, n + 1):
                        f.write(f"{-sign} {i} 0\n")
                    f.write(f"{sign} ")
                    for i in range(2, n + 1):
                        f.write(f"{-i} ")
                    f.write("0\n")

    def start_reader(self, target: Path, old_bytes: bytes):
        state = {"bad": 0, "old": 0, "new": 0, "stop": False,
                 "bad_sample": b""}
        lock = threading.Lock()

        def read_loop() -> None:
            while not state["stop"]:
                try:
                    data = target.read_bytes()
                except FileNotFoundError:
                    continue
                if data == old_bytes:
                    with lock:
                        state["old"] += 1
                elif self.complete_dimacs(data):
                    # Strict streaming parse: a reader that observed the new
                    # generation proves it was complete and consistent.
                    with lock:
                        state["new"] += 1
                else:
                    with lock:
                        state["bad"] += 1
                        if not state["bad_sample"]:
                            state["bad_sample"] = data[:200]
                    # A bad read is the gate violation we are hunting; stop
                    # hammering so the sample is preserved.
                    state["stop"] = True

        thread = threading.Thread(target=read_loop, daemon=True)
        thread.start()
        return thread, state

    @staticmethod
    def complete_dimacs_cheap(data: bytes) -> bool:
        # Fast tail/header probe used by callers that cannot afford a full
        # parse on every poll.  Every generation emitted by the atomic
        # writer is one or more DIMACS clause lines ending with '0\n'.
        if not (data.startswith(b"p cnf ") and data.endswith(b"0\n")):
            return False
        try:
            first = data.split(b"\n", 1)[0].split()
            int(first[2])
            int(first[3])
        except (IndexError, ValueError):
            return False
        return True

    def scenario_concurrent_readers(self) -> None:
        self.section(f"2. concurrent readers during a large rewrite "
                     f"(n={self.big_n})")
        d = self.root / "concurrent"
        d.mkdir(parents=True)
        big = d / "big.cnf"
        self.generate_big_formula(big, self.big_n)
        target = d / "big-target.cnf"
        old_bytes = self.snapshot_old_generation(target)

        thread, state = self.start_reader(target, old_bytes)
        log = (d / "kissat.log").open("wb")
        proc = subprocess.Popen(
            [str(self.kissat), "-q", "-n", str(big), "-o", str(target)],
            stdout=log, stderr=subprocess.STDOUT)
        rc = proc.wait(timeout=300)
        log.close()
        # Let the reader sample and strictly parse the switched new
        # generation before asking it to stop.
        time.sleep(0.1)
        state["stop"] = True
        thread.join(timeout=30)

        self.check("large rewrite exits 10", rc == 10, f"rc={rc}")
        self.check("concurrent reader never saw a half file",
                   state["bad"] == 0,
                   f"bad reads={state['bad']} sample="
                   f"{state['bad_sample'][:80]!r}")
        self.check("concurrent reader observed complete new generation",
                   state["new"] > 0,
                   f"old reads={state['old']} new reads={state['new']}")
        print(f"    reader observations: old={state['old']} "
              f"new={state['new']} bad={state['bad']}")

        new_bytes = target.read_bytes()
        try:
            v, c, n = self.validate_dimacs(new_bytes)
            self.check(f"large output consistent DIMACS (p cnf {v} {c}, "
                       f"{n} clauses, {len(new_bytes)} bytes)", True)
        except ValueError as exc:
            self.check("large output consistent DIMACS", False, str(exc))

        rb = self.run_kissat("-q", "-n", str(target), timeout=300)
        self.check("large output readback exits 10", rb.returncode == 10,
                  rb.stderr.decode("ascii", "replace")[:400])
        self.assert_no_fragments(d, "concurrent")

    def wait_for_temp_and_cancel(self, d: Path, target: Path,
                                 timeout: float = 30.0):
        """Poll for the unique temp generation and signal SIGTERM.

        Returns (outcome, temp_name): outcome is 'signalled' when the
        cancellation signal was sent while the temp file existed, or
        'finished' if the solver completed before the temp was observed.
        """
        proc = subprocess.Popen(
            [str(self.kissat), "-q", "-n",
             str(d / "cancel-big.cnf"), "-o", str(target)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        prefix = "." + target.name + "."
        deadline = time.monotonic() + timeout
        temp_name = None
        while proc.poll() is None and time.monotonic() < deadline:
            try:
                for entry in d.iterdir():
                    if entry.name.startswith(prefix) and entry.is_file():
                        temp_name = entry.name
                        break
            except FileNotFoundError:
                pass
            if temp_name:
                os.kill(proc.pid, signal.SIGTERM)
                return "signalled", temp_name, proc
            time.sleep(0.0005)
        if proc.poll() is None:
            proc.kill()
            proc.wait()
            return "timeout", None, proc
        return "finished", None, proc

    def scenario_cancellation(self) -> None:
        self.section("3. cancellation mid-rewrite (SIGTERM) and retry")
        d = self.root / "cancel"
        d.mkdir(parents=True)
        big = d / "cancel-big.cnf"
        self.generate_big_formula(big, self.big_n)
        target = d / "cancel-target.cnf"
        old_bytes = self.snapshot_old_generation(target)

        # Up to three attempts to actually hit the write window; the
        # invariants are strict only when the signal lands mid-write.
        outcome = None
        proc = None
        temp_name = None
        for attempt in range(3):
            thread, state = self.start_reader(target, old_bytes)
            outcome, temp_name, proc = self.wait_for_temp_and_cancel(
                d, target)
            if outcome == "signalled":
                rc = proc.wait(timeout=30)
                state["stop"] = True
                thread.join(timeout=10)
                self._evaluate_cancel(d, target, old_bytes, state, rc,
                                     temp_name, attempt)
                break
            # Completed before the temp was spotted (or timeout): stop the
            # reader and retry with a fresh target to widen the window.
            state["stop"] = True
            thread.join(timeout=10)
            if outcome == "finished":
                # The rewrite simply won the race; reset the target to the
                # old snapshot and try again with a larger formula.
                target.write_bytes(old_bytes)
                continue
            self.check("cancellation attempt produced a process result",
                       False, f"outcome={outcome}")
            break
        else:
            self.check("cancellation landed during the temp write window",
                       False, "could not observe the temporary generation")
            return

        if outcome != "signalled":
            return

        # Retry from the preserved old snapshot with the condition gone
        # (here: no fault at all) and verify a successful new generation.
        retry = self.run_kissat("-q", "-n", str(big), "-o", str(target),
                                timeout=300)
        self.check("retry after cancellation exits 10",
                   retry.returncode == 10,
                   retry.stderr.decode("ascii", "replace")[:400])
        try:
            self.validate_dimacs(target.read_bytes())
            valid = True
        except ValueError as exc:
            valid = False
            print(f"    validator: {exc}")
        self.check("retried output is complete consistent DIMACS", valid)
        rb = self.run_kissat("-q", "-n", str(target), timeout=300)
        self.check("retried output readback exits 10",
                   rb.returncode == 10,
                   rb.stderr.decode("ascii", "replace")[:400])
        self.assert_no_fragments(d, "cancel-after-retry")

    def _evaluate_cancel(self, d: Path, target: Path, old_bytes: bytes,
                         reader_state: dict, rc: int, temp_name: str,
                         attempt: int) -> None:
        print(f"    cancellation attempt {attempt + 1}: SIGTERM sent while "
              f"temp '{temp_name}' was open; child rc={rc}")
        # kissat's signal trampoline catches SIGTERM, runs cleanup and
        # re-raises with the default disposition -> death by SIGTERM (-15).
        self.check("cancelled child terminated by SIGTERM (-15)",
                   rc == -signal.SIGTERM, f"rc={rc}")
        self.check("concurrent reader saw no half file during cancel",
                   reader_state["bad"] == 0,
                   f"bad={reader_state['bad']} sample="
                   f"{reader_state['bad_sample'][:80]!r}")
        current = target.read_bytes() if target.exists() else b""
        self.check("old snapshot target is byte-identical after cancel "
                   "(rename never committed)",
                   current == old_bytes,
                   f"target size={len(current)} old size={len(old_bytes)}")
        leftovers = self.temp_fragments(d)
        self.check("cancellation removed the temporary fragment",
                   not leftovers, f"leftovers={leftovers}")
        # The specific temp we signalled against must be gone.
        self.check(f"signalled temp {temp_name} is unlinked",
                   not (d / temp_name).exists())

    def scenario_unwritable(self) -> None:
        self.section("4. unwritable target: failure preserves the old "
                     "snapshot; repair and retry")
        samples_dir = self.root / "unwritable-samples"
        samples = self.write_fixed_samples(samples_dir)

        # Case A: the target's directory is read-only.
        d = self.root / "unwritable-dir"
        rodir = d / "ro"
        rodir.mkdir(parents=True)
        target = rodir / "target.cnf"
        old_bytes = self.snapshot_old_generation(target)
        os.chmod(rodir, 0o555)
        try:
            proc = self.run_kissat("-q", str(samples["sat.cnf"]),
                                   "-o", str(target))
            err = proc.stderr.decode("ascii", "replace")
            self.check("read-only directory: rewrite fails non-zero",
                       proc.returncode != 0, f"rc={proc.returncode}")
            self.check("read-only directory: error reported",
                       "writable" in err or "atomic" in err or
                       "temporary" in err, f"stderr={err[:300]!r}")
            self.check("read-only directory: old target intact",
                       target.read_bytes() == old_bytes)
            entries = sorted(e.name for e in rodir.iterdir())
            self.check("read-only directory: no temp fragment created",
                       entries == ["target.cnf"], f"entries={entries}")
        finally:
            os.chmod(rodir, 0o755)

        retry = self.run_kissat("-q", str(samples["sat.cnf"]),
                               "-o", str(target))
        self.check("after repairing directory permission: retry exits 10",
                   retry.returncode == 10,
                   retry.stderr.decode("ascii", "replace")[:400])
        self.check("after repair: target replaced by complete new generation",
                   target.read_bytes() != old_bytes and
                   self.complete_dimacs(target.read_bytes()))
        self.readback_status(target, 10, "SATISFIABLE")
        self.assert_no_fragments(rodir, "readonly-dir-retry")

        # Case B: the existing target file itself is read-only while its
        # directory stays writable.  The pre-flight writability check must
        # reject the rewrite instead of replacing the protected snapshot.
        d2 = self.root / "unwritable-file"
        d2.mkdir(parents=True)
        target2 = d2 / "target.cnf"
        old_bytes2 = self.snapshot_old_generation(target2)
        os.chmod(target2, 0o444)
        try:
            proc = self.run_kissat("-q", str(samples["sat.cnf"]),
                                   "-o", str(target2))
            err = proc.stderr.decode("ascii", "replace")
            self.check("read-only target file: rewrite fails non-zero",
                       proc.returncode != 0, f"rc={proc.returncode}")
            self.check("read-only target file: old snapshot intact",
                       target2.read_bytes() == old_bytes2)
            self.assert_no_fragments(d2, "readonly-file")
        finally:
            os.chmod(target2, 0o644)

        retry2 = self.run_kissat("-q", str(samples["sat.cnf"]),
                                "-o", str(target2))
        self.check("after repairing file permission: retry exits 10",
                   retry2.returncode == 10,
                   retry2.stderr.decode("ascii", "replace")[:400])
        self.check("after repair: read-only target rewritten completely",
                   self.complete_dimacs(target2.read_bytes()))
        self.readback_status(target2, 10, "SATISFIABLE")

        # Case C: the parent directory does not exist.
        d3 = self.root / "missing-parent"
        target3 = d3 / "no-such-dir" / "out.cnf"
        proc = self.run_kissat("-q", str(samples["unsat.cnf"]),
                               "-o", str(target3))
        self.check("missing parent: rewrite fails non-zero",
                   proc.returncode != 0, f"rc={proc.returncode}")
        self.check("missing parent: no target created",
                   not target3.exists())
        self.check("missing parent: no temp fragments in work root",
                   self.temp_fragments(self.root) == [])

        # Case D: the target path is an existing directory.
        d4 = self.root / "target-is-dir"
        dir_target = d4 / "out.cnf"
        dir_target.mkdir(parents=True)
        proc = self.run_kissat("-q", str(samples["sat.cnf"]),
                               "-o", str(dir_target))
        self.check("target is directory: rewrite fails non-zero",
                   proc.returncode != 0, f"rc={proc.returncode}")
        self.check("target is directory: directory still present",
                   dir_target.is_dir())
        self.assert_no_fragments(d4, "target-is-dir")

    # -- run ---------------------------------------------------------------

    def run(self) -> int:
        print(f"kissat binary: {self.kissat}")
        print(f"work directory: {self.root}")
        print(f"big formula size: {self.big_n} variables/clauses")
        try:
            self.scenario_success()
            self.scenario_concurrent_readers()
            self.scenario_cancellation()
            self.scenario_unwritable()
        except subprocess.TimeoutExpired as exc:
            self.failures.append(f"timeout: {exc}")
        except Exception as exc:  # noqa: BLE001 - report any gate harness bug
            self.failures.append(f"harness error: {type(exc).__name__}: {exc}")
            import traceback
            traceback.print_exc()

        print("\n------------------------------------------------------------")
        print(f"checks passed: {self.passed}")
        if self.failures:
            print(f"GATE FAILED: {len(self.failures)} problem(s):")
            for failure in self.failures:
                print(f"  - {failure}")
            self.cleanup()
            return 1
        print("ALL ATOMIC REWRITE GATES PASSED")
        self.cleanup()
        return 0


def resolve_kissat(explicit: str | None) -> Path:
    if explicit:
        path = Path(explicit).resolve()
        if not path.is_file() and not os.access(path, os.X_OK):
            raise GateFailure(f"kissat binary not executable: {path}")
        return path
    env = os.environ.get("KISSAT_BIN")
    if env:
        return Path(env).resolve()
    for candidate in (ROOT / "build" / "kissat", ROOT / "kissat"):
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    raise GateFailure(
        "could not find kissat; run 'test/run_atomic_rewrite_gate.sh' "
        "(it configures and builds), or build with './configure && make', "
        "or set KISSAT_BIN=/path/to/kissat")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kissat", help="path to the kissat binary")
    parser.add_argument("--keep", action="store_true",
                        help="keep the temporary work directory")
    parser.add_argument(
        "--big-n", type=int,
        default=int(os.environ.get("ATOMIC_GATE_BIG_N", "800000")),
        help="size of the large formula for concurrency/cancel windows "
             "(default: 800000)")
    args = parser.parse_args()

    try:
        kissat = resolve_kissat(args.kissat)
    except GateFailure as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    gate = Gate(kissat, keep=args.keep, big_n=args.big_n)
    return gate.run()


if __name__ == "__main__":
    sys.exit(main())
