#ifndef _atomic_h_INCLUDED
#define _atomic_h_INCLUDED

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

// Callback writing the complete new generation to the open temporary file.
// Returning false aborts the rewrite and causes the temporary file to be
// removed; the target path and its previous contents stay untouched.
typedef bool (*kissat_atomic_write_callback) (void *state, FILE *out);

// Atomically replace 'path' with the complete contents produced by 'write'.
//
// The new generation is written to a uniquely named hidden temporary file
// in the same directory as 'path' (so that the final rename is atomic and
// does not cross file systems).  The temporary file is flushed and synced
// before it is atomically renamed over 'path'.  Concurrent readers of
// 'path' thus observe either the complete previous generation or the
// complete new generation, never a truncated or half-written file.
//
// On every failure (bad path, temporary file creation, callback error,
// write/flush/sync/close error or rename failure) the temporary file is
// removed and 'path' is left exactly as it was.  A catchable signal while
// the temporary generation is open also removes it through the signal
// cleanup hook.  If 'error'/'error_size' are non-NULL a NUL-terminated
// description of the failure (including the 'errno' text) is stored there.
// Returns true only after the rename succeeded.
bool kissat_atomic_write_file (const char *path,
                               kissat_atomic_write_callback write,
                               void *state, char *error, size_t error_size);

#endif
