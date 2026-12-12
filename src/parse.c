#include "parse.h"
#include "collect.h"
#include "internal.h"
#include "print.h"
#include "profile.h"
#include "resize.h"

#include <ctype.h>
#include <inttypes.h>
#include <string.h>

#define size_buffer (1u << 20)

struct read_buffer {
  unsigned char chars[size_buffer];
  size_t pos, end;
};

typedef struct read_buffer read_buffer;

// Tracks the 1-based character position of the next unread character as
// well as the position of the character (or end-of-file marker) that was
// read most recently.  This is kept separate from the historical 'lineno'
// counter so that the human-readable diagnostics stay byte-identical.
typedef struct parse_location {
  uint64_t line, column;
  uint64_t char_line, char_column;
} parse_location;

static size_t fill_buffer (read_buffer *buffer, file *file) {
  buffer->pos = 0;
  buffer->end = kissat_read (file, buffer->chars, size_buffer);
  return buffer->end;
}

// clang-format off

static inline int
next (read_buffer *, file *, uint64_t *, parse_location *)
    ATTRIBUTE_ALWAYS_INLINE;

static inline bool faster_is_digit (int ch) ATTRIBUTE_ALWAYS_INLINE;

// clang-format off

static inline int
next (read_buffer * buffer, file * file, uint64_t * lineno_ptr,
      parse_location * loc)
{
  if (buffer->pos == buffer->end && !fill_buffer (buffer, file))
    {
      loc->char_line = loc->line;
      loc->char_column = loc->column;
      return EOF;
    }
  int ch = buffer->chars[buffer->pos++];
  loc->char_line = loc->line;
  loc->char_column = loc->column;
  if (ch == '\n')
    {
      *lineno_ptr += 1;
      loc->line += 1;
      loc->column = 1;
    }
  else
    loc->column += 1;
  return ch;
}

#define NEXT() next (&buffer, file, &lineno, &loc)

#define RECORD(CATEGORY, LINE, COLUMN) \
do { \
  if (diag) \
    { \
      diag->error = true; \
      diag->category = (CATEGORY); \
      diag->line = (LINE); \
      diag->column = (COLUMN); \
      diag->first_error = true; \
    } \
} while (0)

// Records the position of the character just read.  For end-of-file this
// is the position one past the last byte.  The historical line reported
// in the human-readable message is deliberately left untouched, matching
// the original parser ('*lineno_ptr' is initialized to one by the caller
// and only adjusted by errors for which the original parser did so).

#define FAIL(CATEGORY, STR) \
do { \
  RECORD (CATEGORY, loc.char_line, loc.char_column); \
  return STR; \
} while (0)

// Records an explicitly supplied position, e.g. the first character of a
// complete literal that later turns out to be invalid.

#define FAIL_AT(CATEGORY, STR, LINE, COLUMN) \
do { \
  RECORD (CATEGORY, (LINE), (COLUMN)); \
  return STR; \
} while (0)

// Line-adjusting variant preserving the original behaviour of reporting
// the line on which a newline was read.

#define NONL(CATEGORY, STR) \
do { \
  RECORD (CATEGORY, loc.char_line, loc.char_column); \
  if (ch == '\n') \
    { \
      assert (lineno > 0); \
      lineno--; \
    } \
  *lineno_ptr = lineno; \
  return STR; \
} while (0)

#define NONL_AT(CATEGORY, STR, LINE, COLUMN) \
do { \
  RECORD (CATEGORY, (LINE), (COLUMN)); \
  if (ch == '\n') \
    { \
      assert (lineno > 0); \
      lineno--; \
    } \
  *lineno_ptr = lineno; \
  return STR; \
} while (0)

#define TRY_RELAXED_PARSING "(try '--relaxed' parsing)"

static inline bool
faster_is_digit (int ch)
{
  return '0' <= ch && ch <= '9';
}

#define ISDIGIT(CH) faster_is_digit (CH)

static const char *
parse_dimacs (kissat * solver, file * file, strictness strict,
              uint64_t * lineno_ptr, int * max_var_ptr,
              kissat_parse_diagnostics * diag)
{
  if (diag)
    {
      memset (diag, 0, sizeof *diag);
      diag->category = KISSAT_PARSE_NO_ERROR;
    }
  read_buffer buffer;
  buffer.pos = buffer.end = 0;
  uint64_t lineno = *lineno_ptr = 1;
  parse_location loc = {1, 1, 1, 1};
  bool first = true;
  int ch;
  for (;;)
    {
      ch = NEXT ();
      if (ch == 'p')
	break;
      else if (ch == EOF)
	{
	  if (first)
	    FAIL (KISSAT_PARSE_EMPTY_FILE, "empty file");
	  else
	    FAIL (KISSAT_PARSE_EOF_BEFORE_HEADER,
                  "end-of-file before header");
	}
      first = false;
      if (ch == '\r')
	{
	  ch = NEXT ();
	  if (ch != '\n')
	    FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                  "expected new-line after carriage-return");
	  if (strict == PEDANTIC_PARSING)
	    NONL (KISSAT_PARSE_UNEXPECTED_EMPTY_LINE,
                  "unexpected empty line");
	}
      else if (ch == '\n')
	{
	  if (strict == PEDANTIC_PARSING)
	    NONL (KISSAT_PARSE_UNEXPECTED_EMPTY_LINE,
                  "unexpected empty line");
	}
      else if (ch == 'c')
	{
	START:
	  ch = NEXT ();
	  if (ch == '\n')
	    continue;
	  else if (ch == '\r')
	    {
	      ch = NEXT ();
	      if (ch != '\n')
		FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                      "expected new-line after carriage-return");
	      continue;
	    }
	  else if (ch == EOF)
	    FAIL (KISSAT_PARSE_EOF_IN_HEADER_COMMENT,
                  "end-of-file in header comment");
	  else if (ch == ' ' || ch == '\t')
	    goto START;
#if !defined(NOPTIONS) && defined(EMBEDDED)
	  else if (ch == '-' && GET_OPTION (embedded))
	    {
	      ch = NEXT ();
	      if (ch != '-')
		goto COMPLETE;

	      char name[32];
	      unsigned pos = 0;
	      while ('a' <= (ch = NEXT ()) && ch <= 'z')
		{
		  assert (pos < sizeof name);
		  name[pos++] = ch;
		  if (pos == sizeof name)
		    goto COMPLETE;
		}
	      if (ch == '\r')
		{
		  ch = NEXT ();
		  if (ch != '\n')
		    FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                          "expected new-line after carriage-return");
		}
	      if (ch == '\n')
		continue;
	      if (ch != '=')
		goto COMPLETE;
	      assert (pos < sizeof name);
	      name[pos++] = 0;

	      pos = 0;
	      ch = NEXT ();
	      int sign;
	      if (ch == '-')
		{
		  ch = NEXT ();
		  sign = -1;
		}
	      else
		sign = 1;
	      if (!ISDIGIT (ch))
		goto COMPLETE;
	      int arg = ch - '0';
	      while (ISDIGIT (ch = NEXT ()))
		{
		  if (INT_MAX / 10 < arg)
		    goto COMPLETE;
		  arg *= 10;
		  int digit = ch - '0';
		  if (INT_MAX - digit < arg)
		    goto COMPLETE;
		  arg += digit;
		}
	      while (ch == ' ' || ch == '\t')
		ch = NEXT ();
	      if (ch == '\r')
		{
		  ch = NEXT ();
		  if (ch != '\n')
		    FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                          "expected new-line after carriage-return");
		}
	      if (ch != '\n')
		goto COMPLETE;
	      arg *= sign;
	      const opt *const opt = kissat_options_has (name);
	      if (opt)
		{
		  (void) kissat_options_set_opt (&solver->options, opt, arg);
		  kissat_verbose (solver,
				  "parsed embedded option '--%s=%d'",
				  name, arg);
		}
	      else
		kissat_warning (solver,
				"invalid embedded option '--%s=%d'",
				name, arg);
	      continue;
	    }
	  else
#endif
	    {
	      while ((ch = NEXT ()) != '\n')
#if !defined(NOPTIONS) && defined(EMBEDDED)
	      COMPLETE:
#endif
		if (ch == EOF)
		  FAIL (KISSAT_PARSE_EOF_IN_HEADER_COMMENT,
                        "end-of-file in header comment");
		else if (ch == '\r')
		  {
		    ch = NEXT ();
		    if (ch != '\n')
		      FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                            "expected new-line after carriage-return");
		    break;
		  }
	    }
	}
      else
	FAIL (KISSAT_PARSE_UNEXPECTED_LINE_START,
              "expected 'c' or 'p' at start of line");
    }
  assert (ch == 'p');
  ch = NEXT ();
  if (ch != ' ')
    NONL (KISSAT_PARSE_BAD_HEADER, "expected space after 'p'");
  ch = NEXT ();
  if (strict != PEDANTIC_PARSING)
    {
      while (ch == ' ' || ch == '\t')
	ch = NEXT ();
    }
  if (ch != 'c')
    NONL (KISSAT_PARSE_BAD_HEADER, "expected 'c' after 'p '");
  ch = NEXT ();
  if (ch != 'n')
    NONL (KISSAT_PARSE_BAD_HEADER, "expected 'n' after 'p c'");
  ch = NEXT ();
  if (ch != 'f')
    NONL (KISSAT_PARSE_BAD_HEADER, "expected 'n' after 'p cn'");
  ch = NEXT ();
  if (ch != ' ')
    NONL (KISSAT_PARSE_BAD_HEADER, "expected space after 'p cnf'");
  ch = NEXT ();
  if (strict != PEDANTIC_PARSING)
    {
      while (ch == ' ' || ch == '\t')
	ch = NEXT ();
    }
  if (!ISDIGIT (ch))
    NONL (KISSAT_PARSE_BAD_HEADER, "expected digit after 'p cnf '");
  int variables = ch - '0';
  while (ISDIGIT (ch = NEXT ()))
    {
      if (EXTERNAL_MAX_VAR / 10 < variables)
	FAIL (KISSAT_PARSE_MAXIMUM_VARIABLE_TOO_LARGE,
              "maximum variable too large");
      variables *= 10;
      const int digit = ch - '0';
      if (EXTERNAL_MAX_VAR - digit < variables)
	FAIL (KISSAT_PARSE_MAXIMUM_VARIABLE_TOO_LARGE,
              "maximum variable too large");
      variables += digit;
    }
  if (ch == EOF)
    FAIL (KISSAT_PARSE_EOF_IN_HEADER,
          "unexpected end-of-file while parsing maximum variable");
  if (ch == '\r')
    {
      ch = NEXT ();
      if (ch != '\n')
	FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
              "expected new-line after carriage-return");
    }
  if (ch == '\n')
    NONL (KISSAT_PARSE_BAD_HEADER,
          "unexpected new-line after maximum variable");
  if (ch != ' ')
    FAIL (KISSAT_PARSE_BAD_HEADER,
          "expected space after maximum variable");
  ch = NEXT ();
  if (strict != PEDANTIC_PARSING)
    {
      while (ch == ' ' || ch == '\t')
	ch = NEXT ();
    }
  if (!ISDIGIT (ch))
    FAIL (KISSAT_PARSE_BAD_HEADER,
          "expected number of clauses after maximum variable");
  uint64_t clauses = ch - '0';
  while (ISDIGIT (ch = NEXT ()))
    {
      if (UINT64_MAX / 10 < clauses)
	FAIL (KISSAT_PARSE_MAXIMUM_CLAUSES_TOO_LARGE,
              "number of clauses too large");
      clauses *= 10;
      const int digit = ch - '0';
      if (UINT64_MAX - digit < clauses)
	FAIL (KISSAT_PARSE_MAXIMUM_CLAUSES_TOO_LARGE,
              "number of clauses too large");
      clauses += digit;
    }
  if (ch == EOF)
    FAIL (KISSAT_PARSE_EOF_IN_HEADER,
          "unexpected end-of-file while parsing number of clauses");
  if (strict != PEDANTIC_PARSING)
    {
      while (ch == ' ' || ch == '\t')
	ch = NEXT ();
    }
  if (ch == '\r')
    {
      ch = NEXT ();
      if (ch != '\n')
	FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
              "expected new-line after carriage-return");
    }
  if (ch == EOF)
    FAIL (KISSAT_PARSE_EOF_IN_HEADER,
          "unexpected end-of-file after parsing number of clauses");
  if (ch != '\n')
    FAIL (KISSAT_PARSE_BAD_HEADER,
          "expected new-line after parsing number of clauses");
  kissat_message (solver,
		  "parsed 'p cnf %d %" PRIu64 "' header", variables, clauses);
  *max_var_ptr = variables;
  kissat_reserve (solver, variables);
  uint64_t parsed = 0;
  int lit = 0;
  for (;;)
    {
      ch = NEXT ();
      if (ch == ' ')
	continue;
      if (ch == '\t')
	continue;
      if (ch == '\n')
	continue;
      if (ch == '\r')
	{
	  ch = NEXT ();
	  if (ch != '\n')
	    FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                  "expected new-line after carriage-return");
	  continue;
	}
      if (ch == 'c')
	{
	  while ((ch = NEXT ()) != '\n')
	    if (ch == EOF)
	      {
		if (strict != PEDANTIC_PARSING)
		  break;
		FAIL (KISSAT_PARSE_EOF_IN_BODY_COMMENT,
                      "unexpected end-of-file in comment after header");
	      }
	  if (ch == EOF)
	    break;
	  continue;
	}
      if (ch == EOF)
	break;
      // Remember where this literal starts so that errors which are a
      // property of the whole literal (out-of-range index or an excess
      // clause terminator) point at its first character.
      const uint64_t token_line = loc.char_line;
      const uint64_t token_column = loc.char_column;
      int sign;
      if (ch == '-')
	{
	  ch = NEXT ();
	  if (ch == EOF)
	    FAIL (KISSAT_PARSE_EOF_AFTER_SIGN,
                  "unexpected end-of-file after '-'");
	  if (ch == '\n')
	    NONL (KISSAT_PARSE_INVALID_LITERAL,
                  "unexpected new-line after '-'");
	  if (!ISDIGIT (ch))
	    FAIL (KISSAT_PARSE_INVALID_LITERAL, "expected digit after '-'");
	  if (ch == '0')
	    FAIL (KISSAT_PARSE_INVALID_LITERAL,
                  "expected non-zero digit after '-'");
	  sign = -1;
	}
      else if (!ISDIGIT (ch))
	FAIL (KISSAT_PARSE_INVALID_LITERAL, "expected digit or '-'");
      else
	sign = 1;
      assert (ISDIGIT (ch));
      int idx = ch - '0';
      while (ISDIGIT (ch = NEXT ()))
	{
	  if (EXTERNAL_MAX_VAR / 10 < idx)
	    FAIL (KISSAT_PARSE_VARIABLE_INDEX_TOO_LARGE,
                  "variable index too large");
	  idx *= 10;
	  const int digit = ch - '0';
	  if (EXTERNAL_MAX_VAR - digit < idx)
	    FAIL (KISSAT_PARSE_VARIABLE_INDEX_TOO_LARGE,
                  "variable index too large");
	  idx += digit;
	}
      if (ch == EOF)
	{
	  if (strict == PEDANTIC_PARSING)
	    {
	      if (idx)
		FAIL (KISSAT_PARSE_EOF_AFTER_LITERAL,
                      "unexpected end-of-file after literal");
	      else
		FAIL (KISSAT_PARSE_EOF_AFTER_TRAILING_ZERO,
                      "unexpected end-of-file after trailing zero");
	    }
	}
      else if (ch == '\r')
	{
	  ch = NEXT ();
	  if (ch != '\n')
	    FAIL (KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE,
                  "expected new-line after carriage-return");
	}
      else if (ch == 'c')
	{
	  while ((ch = NEXT ()) != '\n')
	    if (ch == EOF)
	      {
		if (strict != PEDANTIC_PARSING)
		  break;
		FAIL (KISSAT_PARSE_EOF_IN_BODY_COMMENT,
                      "unexpected end-of-file in comment after literal");
	      }
	}
      else if (ch != ' ' && ch != '\t' && ch != '\n')
	FAIL (KISSAT_PARSE_INVALID_LITERAL,
              "expected white space after literal");
      if (strict != RELAXED_PARSING && idx > variables)
	NONL_AT (KISSAT_PARSE_VARIABLE_OUT_OF_RANGE,
                 "maximum variable index exceeded " TRY_RELAXED_PARSING,
                 token_line, token_column);
      if (idx)
	{
	  assert (sign == 1 || sign == -1);
	  assert (idx != INT_MIN);
	  lit = sign * idx;
	}
      else
	{
	  if (strict != RELAXED_PARSING && parsed == clauses)
	    FAIL_AT (KISSAT_PARSE_TOO_MANY_CLAUSES,
                     "too many clauses " TRY_RELAXED_PARSING, token_line,
                     token_column);
	  parsed++;
	  lit = 0;
	}
      kissat_add (solver, lit);
    }
  if (lit)
    FAIL (KISSAT_PARSE_MISSING_TRAILING_ZERO, "trailing zero missing");
  if (strict != RELAXED_PARSING && parsed < clauses)
    {
      if (parsed + 1 == clauses)
	FAIL (KISSAT_PARSE_CLAUSE_COUNT_MISMATCH,
              "one clause missing " TRY_RELAXED_PARSING);
      FAIL (KISSAT_PARSE_CLAUSE_COUNT_MISMATCH,
            "more than one clause missing " TRY_RELAXED_PARSING);
    }

  *lineno_ptr = lineno;

  return 0;
}

const char *kissat_parse_category_name (kissat_parse_category category) {
  switch (category) {
  case KISSAT_PARSE_NO_ERROR:
    return "none";
  case KISSAT_PARSE_EMPTY_FILE:
    return "empty-file";
  case KISSAT_PARSE_EOF_BEFORE_HEADER:
    return "eof-before-header";
  case KISSAT_PARSE_EOF_IN_HEADER_COMMENT:
    return "eof-in-header-comment";
  case KISSAT_PARSE_EOF_IN_HEADER:
    return "eof-in-header";
  case KISSAT_PARSE_EOF_IN_BODY_COMMENT:
    return "eof-in-body-comment";
  case KISSAT_PARSE_EOF_AFTER_SIGN:
    return "eof-after-sign";
  case KISSAT_PARSE_EOF_AFTER_LITERAL:
    return "eof-after-literal";
  case KISSAT_PARSE_EOF_AFTER_TRAILING_ZERO:
    return "eof-after-trailing-zero";
  case KISSAT_PARSE_CARRIAGE_RETURN_WITHOUT_NEWLINE:
    return "carriage-return-without-newline";
  case KISSAT_PARSE_UNEXPECTED_LINE_START:
    return "unexpected-line-start";
  case KISSAT_PARSE_UNEXPECTED_EMPTY_LINE:
    return "unexpected-empty-line";
  case KISSAT_PARSE_BAD_HEADER:
    return "bad-header";
  case KISSAT_PARSE_MAXIMUM_VARIABLE_TOO_LARGE:
    return "maximum-variable-too-large";
  case KISSAT_PARSE_MAXIMUM_CLAUSES_TOO_LARGE:
    return "maximum-clauses-too-large";
  case KISSAT_PARSE_INVALID_LITERAL:
    return "invalid-literal";
  case KISSAT_PARSE_VARIABLE_INDEX_TOO_LARGE:
    return "variable-index-too-large";
  case KISSAT_PARSE_VARIABLE_OUT_OF_RANGE:
    return "variable-out-of-range";
  case KISSAT_PARSE_TOO_MANY_CLAUSES:
    return "too-many-clauses";
  case KISSAT_PARSE_MISSING_TRAILING_ZERO:
    return "missing-trailing-zero";
  case KISSAT_PARSE_CLAUSE_COUNT_MISMATCH:
    return "clause-count-mismatch";
  default:
    return "unknown";
  }
}

const char *
kissat_parse_dimacs_diagnostics (kissat * solver, strictness strict,
                                 file * file, uint64_t * lineno_ptr,
                                 int * max_var_ptr,
                                 kissat_parse_diagnostics * diag)
{
  START (parse);
  const char *res;
  res = parse_dimacs (solver, file, strict, lineno_ptr, max_var_ptr, diag);
  if (!solver->inconsistent)
    kissat_defrag_watches (solver);
  STOP (parse);
  return res;
}

const char *
kissat_parse_dimacs (kissat *solver,
		     strictness strict,
		     file * file, uint64_t * lineno_ptr, int *max_var_ptr)
{
  return kissat_parse_dimacs_diagnostics (solver, strict, file, lineno_ptr,
                                          max_var_ptr, 0);
}
