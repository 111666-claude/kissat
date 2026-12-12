#include "../src/file.h"
#include "../src/parse.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "test.h"

static bool test_parse (bool expect_parse_error, unsigned strict,
                        const char *path) {
  const char *type;
  switch (strict) {
  default:
  case RELAXED_PARSING:
    type = "relaxed";
    break;
  case NORMAL_PARSING:
    type = "normal";
    break;
  case PEDANTIC_PARSING:
    type = "pedantic";
    break;
  }
  tissat_verbose ("Parsing %svalid '%s' in '%s' mode.",
                  expect_parse_error ? "in" : "", path, type);
  kissat *solver = kissat_init ();
  tissat_init_solver (solver);
  struct file file;
  if (!kissat_open_to_read_file (&file, path))
    FATAL ("could not open '%s' for reading", path);
  uint64_t lineno;
  int max_var;
  const char *error =
      kissat_parse_dimacs (solver, strict, &file, &lineno, &max_var);
  if (expect_parse_error) {
    if (!error)
      FATAL ("%s parsing '%s' succeeded unexpectedly", type, path);
    tissat_verbose ("%s:%" PRIu64 ": %s", path, lineno, error);
  } else if (!expect_parse_error && error) {
    FATAL ("%s parsing failed unexpectedly: %s:%" PRIu64 ": %s", type, path,
           lineno, error);
    tissat_verbose ("found maximum variable '%d' in '%s'", max_var, path);
  }
  kissat_close_file (&file);
  kissat_release (solver);
  return false;
}

static void test_parse_errors (void) {
#define PARSE(STRICT, NAME) \
  do { \
    const char *path = "../test/parse/" #NAME; \
    bool expect_error; \
    if (STRICT == RELAXED_PARSING) \
      expect_error = true; \
    else if (STRICT == NORMAL_PARSING) \
      expect_error = \
          (strict == NORMAL_PARSING || strict == PEDANTIC_PARSING); \
    else \
      assert (STRICT == PEDANTIC_PARSING), \
          expect_error = (strict == PEDANTIC_PARSING); \
    test_parse (expect_error, strict, path); \
  } while (0)
  for (strictness strict = RELAXED_PARSING; strict <= PEDANTIC_PARSING;
       strict++) {
    PARSE (0, emptyfile);
    PARSE (0, onlycomments);
    PARSE (0, eofheadercomment);
    PARSE (0, eofinheaderafterc);
    PARSE (0, eofbeforeheader);
    PARSE (0, eofinheaderafterc);
    PARSE (0, nonlaftercrafterheadliner);
    PARSE (0, onlycr);
    PARSE (0, emptyline);
    PARSE (2, emptyheaderline);
    PARSE (2, emptyheadercrnl);
    PARSE (0, embeddedcrmissingnl);
    PARSE (0, nonlafterinvalidembeddedoption);
    PARSE (0, nocnorp);
    PARSE (0, nospaceafterp);
    PARSE (0, nlafterp);
    PARSE (0, nocafterpspace);
    PARSE (0, nonafterc);
    PARSE (0, nofaftern);
    PARSE (0, nospaceafterf);
    PARSE (0, nodigitafterpcnfspace);
    PARSE (0, toolargevars1);
    PARSE (0, toolargevars2);
    PARSE (0, eofinmaxvar);
    PARSE (0, onlycraftervars);
    PARSE (0, nlaftervars);
    PARSE (0, nospaceaftervars);
    PARSE (0, nodigitaftervarsnspace);
    PARSE (0, toolargeclauses1);
    PARSE (0, toolargeclauses2);
    PARSE (0, nonlaftercrafterheaderline);
    PARSE (0, eofinclauses);
    PARSE (0, nonlafterheaderline);
    PARSE (0, othercharafterheaderline);
    PARSE (0, nonlaftercrinbody);
    PARSE (2, eofbodycomment);
    PARSE (0, eofafterlit);
    PARSE (2, eofafterzero);
    PARSE (0, signeof);
    PARSE (0, nlaftersign);
    PARSE (0, nodigitaftersign);
    PARSE (0, zeroaftersign);
    PARSE (0, anainsteadoflit);
    PARSE (1, toomanyclauses);
    PARSE (0, varidxtoolarge1);
    PARSE (0, varidxtoolarge2);
    PARSE (0, nonlaftercrafterlit);
    PARSE (0, nowsafterlit);
    PARSE (1, varidxexceeded);
    PARSE (0, notrailingzero);
    PARSE (1, oneclausemissing);
    PARSE (1, twoclausesmissing);
    PARSE (2, tabs);
    PARSE (2, headerspaces);
    PARSE (2, eofincommmentafterliteral);
  }
#undef PARSE
}

static void test_parse_coverage (void) {
#define PARSE(STRICT, NAME) \
  do { \
    if (!strict && STRICT) \
      break; \
    if (strict == 1 && STRICT == 2) \
      break; \
    const char *path = "../test/parse/" #NAME; \
    test_parse (false, strict, path); \
  } while (0)
  for (unsigned strict = 0; strict <= 2; strict++) {
    PARSE (0, crnl);
    PARSE (0, signedunit);
    PARSE (0, comments);
    PARSE (0, invalidembeddedoption);
    PARSE (0, embeddedoptiocrnl);
    PARSE (0, embeddedoptioneqmissing);
    PARSE (0, embeddedoptionametoolong);
    PARSE (0, embeddednegative);
    PARSE (0, embeddedcoverage);
    PARSE (0, crnlfile);
  }
#undef PARSE
}

// Verify the structured diagnostics against an independent character
// position table.  Each sample is a small in-memory DIMACS text together
// with the expected (1-based) line, column and stable category of the first
// error.  Positions are absolute character offsets, not derived from any
// diagnostic string.

typedef struct expected_parse_error {
  const char *text;
  unsigned strict;
  kissat_parse_category category;
  uint64_t line;
  uint64_t column;
  const char *what;
} expected_parse_error;

static const expected_parse_error expected_parse_errors[] = {
    // Bad header: 'p' not followed by a space.
    {"pcnf 1 1\n0\n", NORMAL_PARSING, KISSAT_PARSE_BAD_HEADER, 1, 2,
     "bad header after 'p'"},
    // Bad header: non-digit where the maximum variable is expected.
    {"p cnf x 1\n0\n", NORMAL_PARSING, KISSAT_PARSE_BAD_HEADER, 1, 7,
     "bad maximum variable"},
    // Bad header: header must be terminated by a new-line.
    {"p cnf 1 1 x\n0\n", NORMAL_PARSING, KISSAT_PARSE_BAD_HEADER, 1, 11,
     "bad character after clause count"},
    // Missing trailing zero at end-of-file.
    {"p cnf 1 1\n1\n", NORMAL_PARSING, KISSAT_PARSE_MISSING_TRAILING_ZERO,
     3, 1, "missing trailing zero at eof"},
    // Missing trailing zero with trailing blank lines.
    {"p cnf 1 1\n1\n\n", NORMAL_PARSING, KISSAT_PARSE_MISSING_TRAILING_ZERO,
     4, 1, "missing trailing zero after blank line"},
    // Illegal literal: a letter where a digit or '-' is expected.
    {"p cnf 1 1\n  x\n0\n", NORMAL_PARSING, KISSAT_PARSE_INVALID_LITERAL, 2,
     3, "letter instead of literal"},
    // Illegal literal: '-' must be followed by a non-zero digit.
    {"p cnf 1 1\n-0\n0\n", NORMAL_PARSING, KISSAT_PARSE_INVALID_LITERAL, 2,
     2, "minus followed by zero"},
    // Illegal literal: lone '-' at end-of-file.
    {"p cnf 1 1\n-", NORMAL_PARSING, KISSAT_PARSE_EOF_AFTER_SIGN, 2, 2,
     "eof after sign"},
    // Variable index out of range: points at the first character of the
    // literal on the second line.
    {"p cnf 2 1\n3 0\n", NORMAL_PARSING, KISSAT_PARSE_VARIABLE_OUT_OF_RANGE,
     2, 1, "variable out of range"},
    // Variable index out of range after leading white space: column of the
    // literal, not of the new-line.
    {"p cnf 2 1\n  3 0\n", NORMAL_PARSING,
     KISSAT_PARSE_VARIABLE_OUT_OF_RANGE, 2, 3,
     "variable out of range after blanks"},
    // Variable index numerically too large.
    {"p cnf 1 1\n1073741824 0\n", NORMAL_PARSING,
     KISSAT_PARSE_VARIABLE_INDEX_TOO_LARGE, 2, 10,
     "variable index too large"},
    // Too many clauses: the offending literal is the extra trailing zero
    // token on the second body line.
    {"p cnf 1 0\n1 0\n0\n", NORMAL_PARSING, KISSAT_PARSE_TOO_MANY_CLAUSES,
     2, 3, "too many clauses"},
    // Unterminated carriage return: points at the character after '\r'.
    {"p cnf 1 1\n1\rx", NORMAL_PARSING,
     KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE, 2, 3,
     "carriage return without newline"},
    // A first error must not be replaced by a later one: the bad header
    // character comes before the illegal literal.
    {"p cnf 1 1 x\nx\n", NORMAL_PARSING, KISSAT_PARSE_BAD_HEADER, 1, 11,
     "first error wins"},
    // Unexpected line start before the header.
    {"x\np cnf 1 1\n0\n", NORMAL_PARSING,
     KISSAT_PARSE_UNEXPECTED_LINE_START, 1, 1, "unexpected line start"},
    // Empty file.
    {"", NORMAL_PARSING, KISSAT_PARSE_EMPTY_FILE, 1, 1, "empty file"},
    // End-of-file before the header (comment line consumed, no header).
    {"c comment\n", NORMAL_PARSING, KISSAT_PARSE_EOF_BEFORE_HEADER, 2, 1,
     "eof before header"},
};

static const size_t size_expected_parse_errors =
    sizeof expected_parse_errors / sizeof *expected_parse_errors;

static void check_parse_error (const expected_parse_error *expected) {
  kissat *solver = kissat_init ();
  tissat_init_solver (solver);
  struct file file;
  FILE *stream = tmpfile ();
  if (!stream)
    FATAL ("could not create temporary stream for '%s'", expected->what);
  fwrite (expected->text, 1, strlen (expected->text), stream);
  rewind (stream);
  kissat_read_already_open_file (&file, stream, "<memory>");
  uint64_t lineno;
  int max_var;
  kissat_parse_diagnostics diag;
  const char *error = kissat_parse_dimacs_diagnostics (
      solver, (strictness) expected->strict, &file, &lineno, &max_var,
      &diag);
  kissat_close_file (&file);
  fclose (stream);
  if (!error)
    FATAL ("expected a parse error for '%s'", expected->what);
  if (!diag.error)
    FATAL ("structured error flag not set for '%s'", expected->what);
  if (!diag.first_error)
    FATAL ("structured first-error flag not set for '%s'", expected->what);
  if (diag.category != expected->category)
    FATAL ("'%s' reported category '%s' and not '%s'", expected->what,
           kissat_parse_category_name (diag.category),
           kissat_parse_category_name (expected->category));
  if (diag.line != expected->line)
    FATAL ("'%s' reported line %" PRIu64 " and not %" PRIu64,
           expected->what, diag.line, expected->line);
  if (diag.column != expected->column)
    FATAL ("'%s' reported column %" PRIu64 " and not %" PRIu64,
           expected->what, diag.column, expected->column);
  // Repeated runs on the same input must produce identical fields.
  for (unsigned repeat = 0; repeat != 3; repeat++) {
    kissat *again = kissat_init ();
    tissat_init_solver (again);
    struct file repeat_file;
    FILE *repeat_stream = tmpfile ();
    if (!repeat_stream)
      FATAL ("could not create temporary stream for '%s'", expected->what);
    fwrite (expected->text, 1, strlen (expected->text), repeat_stream);
    rewind (repeat_stream);
    kissat_read_already_open_file (&repeat_file, repeat_stream, "<memory>");
    kissat_parse_diagnostics again_diag;
    const char *again_error = kissat_parse_dimacs_diagnostics (
        again, (strictness) expected->strict, &repeat_file, &lineno,
        &max_var, &again_diag);
    kissat_close_file (&repeat_file);
    fclose (repeat_stream);
    if (!again_error)
      FATAL ("repeated parse of '%s' did not fail", expected->what);
    if (again_diag.line != diag.line || again_diag.column != diag.column ||
        again_diag.category != diag.category ||
        again_diag.error != diag.error ||
        again_diag.first_error != diag.first_error)
      FATAL ("repeated parse of '%s' changed the diagnostics",
             expected->what);
    kissat_release (again);
  }
  // A successful parse of a fresh, legal input after a failure must be
  // independent of the failed state.
  kissat *fresh = kissat_init ();
  tissat_init_solver (fresh);
  struct file ok_file;
  static const char legal[] = "p cnf 1 1\n-1 0\n";
  FILE *legal_stream = tmpfile ();
  if (!legal_stream)
    FATAL ("could not create temporary stream for legal input");
  fwrite (legal, 1, strlen (legal), legal_stream);
  rewind (legal_stream);
  kissat_read_already_open_file (&ok_file, legal_stream, "<memory>");
  kissat_parse_diagnostics ok_diag;
  const char *ok_error = kissat_parse_dimacs_diagnostics (
      fresh, (strictness) expected->strict, &ok_file, &lineno, &max_var,
      &ok_diag);
  kissat_close_file (&ok_file);
  fclose (legal_stream);
  if (ok_error)
    FATAL ("legal input after '%s' failed with '%s'", expected->what,
           ok_error);
  if (ok_diag.error || ok_diag.first_error)
    FATAL ("successful parse after '%s' kept a stale diagnostic",
           expected->what);
  if (ok_diag.category != KISSAT_PARSE_NO_ERROR)
    FATAL ("successful parse after '%s' kept a stale category",
           expected->what);
  kissat_release (fresh);
  kissat_release (solver);
}

static void test_parse_diagnostics (void) {
  for (size_t i = 0; i != size_expected_parse_errors; i++)
    check_parse_error (expected_parse_errors + i);
}

void tissat_schedule_parse (void) {
  if (tissat_found_test_directory)
    SCHEDULE_FUNCTION (test_parse_errors);
  if (tissat_found_test_directory)
    SCHEDULE_FUNCTION (test_parse_coverage);
  SCHEDULE_FUNCTION (test_parse_diagnostics);
}
