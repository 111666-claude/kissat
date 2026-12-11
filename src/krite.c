#include "krite.h"
#include "inline.h"
#include "internal.h"
#include "watch.h"

#include <inttypes.h>

static size_t count_binary_dimacs_clauses (kissat *solver) {
  size_t count = 0;
  assert (solver->watching);
  if (solver->watching) {
    for (all_literals (ilit))
      for (all_binary_blocking_watches (watch, WATCHES (ilit)))
        if (watch.type.binary) {
          const unsigned iother = watch.binary.lit;
          if (iother < ilit)
            continue;
          count++;
        }
  } else {
    for (all_literals (ilit))
      for (all_binary_large_watches (watch, WATCHES (ilit)))
        if (watch.type.binary) {
          const unsigned iother = watch.binary.lit;
          if (iother < ilit)
            continue;
          count++;
        }
  }
  return count;
}

static size_t count_irredundant_dimacs_clauses (kissat *solver) {
  size_t count = 0;
  for (all_clauses (c))
    if (!c->garbage && !c->redundant)
      count++;
  return count;
}

static void write_binary_dimacs_clauses (kissat *solver, FILE *file) {
  assert (solver->watching);
  if (solver->watching) {
    for (all_literals (ilit))
      for (all_binary_blocking_watches (watch, WATCHES (ilit)))
        if (watch.type.binary) {
          const unsigned iother = watch.binary.lit;
          if (iother < ilit)
            continue;
          const int elit = kissat_export_literal (solver, ilit);
          const int eother = kissat_export_literal (solver, iother);
          fprintf (file, "%d %d 0\n", elit, eother);
        }
  } else {
    for (all_literals (ilit))
      for (all_binary_large_watches (watch, WATCHES (ilit)))
        if (watch.type.binary) {
          const unsigned iother = watch.binary.lit;
          if (iother < ilit)
            continue;
          const int elit = kissat_export_literal (solver, ilit);
          const int eother = kissat_export_literal (solver, iother);
          fprintf (file, "%d %d 0\n", elit, eother);
        }
  }
}

static void write_irredundant_dimacs_clauses (kissat *solver, FILE *file) {
  for (all_clauses (c))
    if (!c->garbage && !c->redundant) {
      for (all_literals_in_clause (ilit, c)) {
        const int elit = kissat_export_literal (solver, ilit);
        fprintf (file, "%d ", elit);
      }
      fputs ("0\n", file);
    }
}

void kissat_write_dimacs (kissat *solver, FILE *file, int result) {
  size_t imported = SIZE_STACK (solver->import);
  if (imported)
    imported--;

  // The header clause count has to match the body exactly: the DIMACS
  // parser rejects both missing and excess clauses in its default mode.
  uint64_t clauses = count_binary_dimacs_clauses (solver) +
                     count_irredundant_dimacs_clauses (solver);

  // A formula solved as UNSAT may have obtained its contradiction entirely
  // through root-level unit propagation and clause shrinking (for example
  // an input consisting of complementary units or the empty clause itself).
  // In that case the surviving clause database no longer contains any
  // clause witnessing unsatisfiability and the rewritten formula would read
  // back as satisfiable.  Recording the derived empty clause makes the
  // rewritten generation unambiguously UNSAT, so reading it back with the
  // same parser preserves the solving status and exit code.
  if (result == 20)
    clauses++;

  fprintf (file, "p cnf %zu %" PRIu64 "\n", imported, clauses);
  write_binary_dimacs_clauses (solver, file);
  write_irredundant_dimacs_clauses (solver, file);
  if (result == 20)
    fputs ("0\n", file);
}
