#ifndef _parse_h_INCLUDED
#define _parse_h_INCLUDED

#include "file.h"

enum strictness {
  RELAXED_PARSING = 0,
  NORMAL_PARSING = 1,
  PEDANTIC_PARSING = 2,
};

typedef enum strictness strictness;

// Stable, non-localized classification of DIMACS parse errors.  Numerical
// values are part of the machine-readable interface and must not be
// reordered.  Automated users should match the names returned by
// 'kissat_parse_category_name' rather than the human-readable diagnostic
// text, which is not localized but may still be reworded.

typedef enum kissat_parse_category {
  KISSAT_PARSE_NO_ERROR = 0,
  KISSAT_PARSE_EMPTY_FILE,
  KISSAT_PARSE_EOF_BEFORE_HEADER,
  KISSAT_PARSE_EOF_IN_HEADER_COMMENT,
  KISSAT_PARSE_EOF_IN_HEADER,
  KISSAT_PARSE_EOF_IN_BODY_COMMENT,
  KISSAT_PARSE_EOF_AFTER_SIGN,
  KISSAT_PARSE_EOF_AFTER_LITERAL,
  KISSAT_PARSE_EOF_AFTER_TRAILING_ZERO,
  KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
  KISSAT_PARSE_UNEXPECTED_LINE_START,
  KISSAT_PARSE_UNEXPECTED_EMPTY_LINE,
  KISSAT_PARSE_BAD_HEADER,
  KISSAT_PARSE_MAXIMUM_VARIABLE_TOO_LARGE,
  KISSAT_PARSE_MAXIMUM_CLAUSES_TOO_LARGE,
  KISSAT_PARSE_INVALID_LITERAL,
  KISSAT_PARSE_VARIABLE_INDEX_TOO_LARGE,
  KISSAT_PARSE_VARIABLE_OUT_OF_RANGE,
  KISSAT_PARSE_TOO_MANY_CLAUSES,
  KISSAT_PARSE_MISSING_TRAILING_ZERO,
  KISSAT_PARSE_CLAUSE_COUNT_MISMATCH,
} kissat_parse_category;

// Structured result of a DIMACS parse.
//
// 'line' and 'column' are 1-based character positions in the input and
// never depend on the formatted diagnostic text.  For an error caused by a
// concrete character they identify the first offending character.  For an
// error detected at end-of-file they identify the position one past the
// last byte.  For an error tied to a complete literal (such as a variable
// index out of range or an excess clause) they identify the first
// character of that literal.
//
// 'first_error' is always true: the parser stops at the first error, so a
// failed parse reports exactly one position and a later error can never
// replace the first one.

typedef struct kissat_parse_diagnostics {
  bool error;
  kissat_parse_category category;
  uint64_t line;
  uint64_t column;
  bool first_error;
} kissat_parse_diagnostics;

struct kissat;

const char *kissat_parse_category_name (kissat_parse_category);

const char *kissat_parse_dimacs (struct kissat *, strictness, file *,
                                 uint64_t *linenoptr, int *max_var_ptr);

const char *kissat_parse_dimacs_diagnostics (struct kissat *, strictness,
                                             file *, uint64_t *linenoptr,
                                             int *max_var_ptr,
                                             kissat_parse_diagnostics *);

#endif
