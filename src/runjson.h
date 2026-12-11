#ifndef _runjson_h_INCLUDED
#define _runjson_h_INCLUDED

#include <stdbool.h>
#include <stdint.h>

struct kissat;

// Deterministic machine-readable run report.
//
// The report deliberately contains only stable data: solver result, a
// normalized input summary and normalized integer counters.  It never
// includes wall-clock or process time, memory sizes, process identifiers,
// file paths or any other environment dependent information, so that
// running the same CNF from a file or through '<stdin>' (or running it
// repeatedly in a fresh process) yields byte-identical reports.
//
// Reports are only published by 'kissat_publish_run_report' after a
// complete successful run.  A failed run (e.g. parse error) never touches
// the report path and thus can not replace a previously published report.

typedef struct run_report run_report;

struct run_report {
  const char *path;

  // Normalized input summary.
  uint64_t input_bytes;
  uint64_t header_variables;
  uint64_t header_clauses;
  uint64_t variables_original;
  uint64_t clauses_original;

  // Result of the run.
  int exit_code;
  const char *status;
};

void kissat_init_run_report (run_report *);

// Atomically publish the report.  The data is first written to a
// temporary file in the same directory and then renamed over the
// destination, so a partially written report can never appear at
// 'path'.  Returns 'false' if the report could not be published.
bool kissat_publish_run_report (struct kissat *, const run_report *);

#endif
