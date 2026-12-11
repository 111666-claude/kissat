#define _POSIX_C_SOURCE 200809L

#include "atomic.h"
#include "handle.h"

#include <errno.h>
#include <string.h>

static void atomic_set_error (char *error, size_t error_size,
                              const char *stage, int err) {
  if (!error || !error_size)
    return;
  if (err)
    snprintf (error, error_size, "%s: %s", stage, strerror (err));
  else
    snprintf (error, error_size, "%s", stage);
  error[error_size - 1] = '\0';
}

#if defined(__unix__) || defined(__APPLE__) || defined(__MACH__)

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// Invoked by the signal trampoline when a cancellation signal arrives while
// the temporary generation is open.  The state is the mutable temporary
// path, which stays valid until the atomic write returns and disarms the
// cleanup hook.
static void atomic_remove_temporary (void *state) {
  const char *temp_path = (const char *) state;
  if (temp_path)
    (void) unlink (temp_path);
}

static bool atomic_fsync_directory (const char *dir_path) {
  int fd = open (dir_path, O_RDONLY);
  if (fd < 0)
    return false;
  bool ok = fsync (fd) == 0;
  if (close (fd) != 0)
    ok = false;
  return ok;
}

bool kissat_atomic_write_file (const char *path,
                               kissat_atomic_write_callback write,
                               void *state, char *error,
                               size_t error_size) {
  if (!path || !*path || !write) {
    atomic_set_error (error, error_size, "invalid atomic output path",
                      EINVAL);
    return false;
  }

  const char *last_slash = strrchr (path, '/');

  const char *dir_path;
  char *dir_copy = 0;
  const char *base;

  if (!last_slash) {
    dir_path = ".";
    base = path;
  } else {
    base = last_slash + 1;
    if (!*base) {
      atomic_set_error (error, error_size,
                        "output path is a directory (trailing '/')",
                        EISDIR);
      return false;
    }
    const size_t dir_len = (size_t) (last_slash - path);
    if (!dir_len)
      dir_path = "/";
    else {
      dir_copy = malloc (dir_len + 1);
      if (!dir_copy) {
        atomic_set_error (error, error_size, "out of memory", ENOMEM);
        return false;
      }
      memcpy (dir_copy, path, dir_len);
      dir_copy[dir_len] = '\0';
      dir_path = dir_copy;
    }
  }

  // Preserve the permissions of an existing regular target generation;
  // otherwise use the creation mode restricted by the process umask, just
  // like a plain fopen (path, "w") would.
  const mode_t old_umask = umask (0);
  (void) umask (old_umask);
  mode_t temp_mode = (mode_t) 0666 & ~old_umask;

  struct stat target_stat;
  if (stat (path, &target_stat) == 0 && S_ISREG (target_stat.st_mode))
    temp_mode = target_stat.st_mode & (mode_t) 0777;

  const size_t base_len = strlen (base);
  // "<dir>/.<base>.XXXXXX" plus NUL; the six 'X' are replaced by mkstemp.
  const size_t template_size =
      strlen (dir_path) + 1 + 1 + base_len + 1 + 6 + 1;
  char *temp_path = malloc (template_size);
  if (!temp_path) {
    atomic_set_error (error, error_size, "out of memory", ENOMEM);
    free (dir_copy);
    return false;
  }
  snprintf (temp_path, template_size, "%s/.%s.XXXXXX", dir_path, base);

  bool ok = false;
  int failure_errno = 0;
  const char *failure_stage = 0;
  FILE *temp_file = 0;

  int temp_fd = mkstemp (temp_path);
  if (temp_fd < 0) {
    failure_errno = errno;
    failure_stage = "cannot create temporary file";
    goto finished;
  }

  // A catchable cancellation signal during the write removes the fragment
  // before the process is terminated by the re-raised default disposition.
  kissat_set_signal_cleanup (atomic_remove_temporary, temp_path);

  if (fchmod (temp_fd, temp_mode) != 0) {
    failure_errno = errno;
    failure_stage = "cannot set temporary file permissions";
    goto cleanup_temp;
  }

  temp_file = fdopen (temp_fd, "w");
  if (!temp_file) {
    failure_errno = errno;
    failure_stage = "cannot open temporary file for writing";
    close (temp_fd);
    goto cleanup_temp;
  }

  if (!write (state, temp_file) || ferror (temp_file)) {
    failure_errno = EIO;
    failure_stage = "failed writing new DIMACS generation";
    goto close_temp;
  }

  if (fflush (temp_file) != 0) {
    failure_errno = errno;
    failure_stage = "failed flushing temporary file";
    goto close_temp;
  }

  if (fsync (fileno (temp_file)) != 0) {
    failure_errno = errno;
    failure_stage = "failed syncing temporary file";
    goto close_temp;
  }

  if (fclose (temp_file) != 0) {
    failure_errno = errno;
    failure_stage = "failed closing temporary file";
    temp_file = 0;
    goto cleanup_temp;
  }
  temp_file = 0;

  if (rename (temp_path, path) != 0) {
    failure_errno = errno;
    failure_stage = "cannot atomically replace target file";
    goto cleanup_temp;
  }

  // The rename consumed the temporary directory entry.  Disarm the signal
  // cleanup; a late signal can then only unlink the now non-existent
  // temporary name, while the new generation lives at 'path'.
  kissat_set_signal_cleanup (0, 0);

  // Durability of the rename itself is best effort; the atomic visibility
  // guarantee does not depend on it.  Do this before freeing 'dir_copy',
  // which 'dir_path' may point into.
  (void) atomic_fsync_directory (dir_path);

  free (temp_path);
  temp_path = 0;
  free (dir_copy);
  dir_copy = 0;

  ok = true;
  goto out;

close_temp:
  if (temp_file)
    (void) fclose (temp_file);
  temp_file = 0;
cleanup_temp:
  kissat_set_signal_cleanup (0, 0);
  (void) unlink (temp_path);
finished:
  atomic_set_error (error, error_size,
                    failure_stage ? failure_stage : "atomic rewrite failed",
                    failure_errno);
  free (temp_path);
  free (dir_copy);
out:
  return ok;
}

#else

// Fallback for platforms without the POSIX temporary-file/rename machinery:
// keep the historical direct-write behaviour rather than failing the build.
bool kissat_atomic_write_file (const char *path,
                               kissat_atomic_write_callback write,
                               void *state, char *error,
                               size_t error_size) {
  if (!path || !*path || !write) {
    atomic_set_error (error, error_size, "invalid atomic output path",
                      EINVAL);
    return false;
  }
  FILE *file = fopen (path, "w");
  if (!file) {
    atomic_set_error (error, error_size, "cannot open target file", errno);
    return false;
  }
  bool ok = write (state, file) && !ferror (file);
  if (fflush (file) != 0)
    ok = false;
  if (fclose (file) != 0)
    ok = false;
  if (!ok)
    atomic_set_error (error, error_size, "failed writing output file",
                      errno);
  return ok;
}

#endif
