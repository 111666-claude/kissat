#include "runjson.h"

#include "error.h"
#include "internal.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void kissat_init_run_report (run_report *report) {
  memset (report, 0, sizeof *report);
}

// Counters exported in the "counters" section.  Only plain counters
// (see 'COUNTER' in 'statistics.h') are used here: they are always part
// of the solver even if statistics or metrics collection is disabled at
// configure time, and all of them are normalized integer values without
// any time, memory or path component.

static uint64_t run_counter_value (kissat *solver, unsigned index) {
  const statistics *statistics = &solver->statistics;
  switch (index) {
#define RUN_COUNTER(INDEX, NAME) \
  case INDEX: \
    return statistics->NAME;
    RUN_COUNTER (0, conflicts)
    RUN_COUNTER (1, decisions)
    RUN_COUNTER (2, propagations)
    RUN_COUNTER (3, restarts)
    RUN_COUNTER (4, searches)
    RUN_COUNTER (5, reductions)
    RUN_COUNTER (6, switched)
    RUN_COUNTER (7, units)
    RUN_COUNTER (8, clauses_original)
    RUN_COUNTER (9, clauses_added)
    RUN_COUNTER (10, clauses_learned)
    RUN_COUNTER (11, clauses_irredundant)
    RUN_COUNTER (12, clauses_redundant)
    RUN_COUNTER (13, clauses_binary)
    RUN_COUNTER (14, variables_original)
    RUN_COUNTER (15, variables_activated)
    RUN_COUNTER (16, eliminated)
    RUN_COUNTER (17, subsumed)
    RUN_COUNTER (18, strengthened)
#undef RUN_COUNTER
  default:
    return 0;
  }
}

// Names are emitted in a fixed order so reports stay comparable.
static const char *run_counter_names[] = {
    "conflicts",          "decisions",
    "propagations",       "restarts",
    "searches",           "reductions",
    "switched",           "units",
    "clauses_original",   "clauses_added",
    "clauses_learned",    "clauses_irredundant",
    "clauses_redundant",  "clauses_binary",
    "variables_original", "variables_activated",
    "eliminated",         "subsumed",
    "strengthened",
};

static bool write_run_report (kissat *solver, FILE *file,
                              const run_report *report) {
  fprintf (file, "{\n");
  fprintf (file, "  \"status\": \"%s\",\n", report->status);
  fprintf (file, "  \"exit_code\": %d,\n", report->exit_code);
  fprintf (file, "  \"input\": {\n");
  fprintf (file, "    \"bytes\": %" PRIu64 ",\n", report->input_bytes);
  fprintf (file, "    \"header_variables\": %" PRIu64 ",\n",
           report->header_variables);
  fprintf (file, "    \"header_clauses\": %" PRIu64 ",\n",
           report->header_clauses);
  fprintf (file, "    \"variables\": %" PRIu64 ",\n",
           report->variables_original);
  fprintf (file, "    \"clauses\": %" PRIu64 "\n",
           report->clauses_original);
  fprintf (file, "  },\n");
  fprintf (file, "  \"counters\": {\n");
  const size_t size = sizeof run_counter_names / sizeof *run_counter_names;
  for (size_t i = 0; i < size; i++) {
    fprintf (file, "    \"%s\": %" PRIu64 "%s\n", run_counter_names[i],
             run_counter_value (solver, (unsigned) i),
             i + 1 == size ? "" : ",");
  }
  fprintf (file, "  }\n");
  fprintf (file, "}\n");
  return !ferror (file);
}

static char *directory_of (const char *path) {
  const char *slash = strrchr (path, '/');
  if (!slash) {
    char *dir = malloc (2);
    if (dir)
      memcpy (dir, ".", 2);
    return dir;
  }
  size_t len = (size_t) (slash - path);
  if (!len) {
    char *dir = malloc (2);
    if (dir)
      memcpy (dir, "/", 2);
    return dir;
  }
  char *dir = malloc (len + 1);
  if (!dir)
    return 0;
  memcpy (dir, path, len);
  dir[len] = 0;
  return dir;
}

// Open a freshly created temporary file in 'dir' and return its open
// stream as well as the generated path in '*tmpp'.  The POSIX variant
// uses 'mkstemp' for race-free creation; the strict C99 variant falls
// back to a time stamped name opened with 'fopen'.

static FILE *open_temporary_run_report (const char *dir, char **tmpp) {
  size_t size = strlen (dir) + 32;
  char *tmp = malloc (size);
  if (!tmp)
    return 0;
#if !defined(__STRICT_ANSI__)
  if (snprintf (tmp, size, "%s/.runjson.XXXXXX", dir) >= (int) size) {
    free (tmp);
    return 0;
  }
  int fd = mkstemp (tmp);
  if (fd < 0) {
    free (tmp);
    return 0;
  }
  FILE *file = fdopen (fd, "w");
  if (!file) {
    close (fd);
    remove (tmp);
    free (tmp);
    return 0;
  }
#else
  static unsigned counter;
  unsigned attempts = 0;
  FILE *file = 0;
  do {
    snprintf (tmp, size, "%s/.runjson.%" PRIu64 ".%u.tmp", dir,
              (uint64_t) time (0), counter++);
    file = fopen (tmp, "w");
  } while (!file && errno == EEXIST && ++attempts < 8);
  if (!file) {
    free (tmp);
    return 0;
  }
#endif
  *tmpp = tmp;
  return file;
}

bool kissat_publish_run_report (kissat *solver, const run_report *report) {
  const char *path = report->path;
  if (!path)
    return true;

  char *dir = directory_of (path);
  if (!dir) {
    kissat_error ("out-of-memory preparing run report '%s'", path);
    return false;
  }

  // Build the report in a temporary file next to the destination and
  // atomically rename it into place.  Until the rename succeeds the
  // destination is untouched, hence a failed or interrupted publication
  // can never clobber a previously published complete report.
  char *tmp = 0;
  FILE *file = open_temporary_run_report (dir, &tmp);
  if (!file) {
    kissat_error ("failed to create temporary run report in '%s': %s", dir,
                  strerror (errno));
    free (dir);
    return false;
  }

  bool ok = write_run_report (solver, file, report);
  if (ok && fflush (file))
    ok = false;
  if (fclose (file))
    ok = false;

  if (!ok) {
    kissat_error ("failed to write run report '%s'", path);
    remove (tmp);
    free (tmp);
    free (dir);
    return false;
  }

  if (rename (tmp, path)) {
    kissat_error ("failed to publish run report '%s': %s", path,
                  strerror (errno));
    remove (tmp);
    free (tmp);
    free (dir);
    return false;
  }

  free (tmp);
  free (dir);
  return true;
}
