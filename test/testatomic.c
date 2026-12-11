#define _POSIX_C_SOURCE 200809L

#include "../src/atomic.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "test.h"

static const char old_formula[] = "p cnf 1 1\n1 0\n";
static const char new_formula[] = "p cnf 1 1\n0\n";

static bool write_string_callback (void *state, FILE *file) {
  const char *content = (const char *) state;
  return fputs (content, file) != EOF;
}

static bool write_failing_callback (void *state, FILE *file) {
  (void) state;
  (void) file;
  return false;
}

static void make_temp_directory (char *buffer, size_t size) {
  assert (size > 32);
  snprintf (buffer, size, "/tmp/tissat-atomic-XXXXXX");
  assert (mkdtemp (buffer));
}

static void write_text_file (const char *path, const char *content) {
  FILE *file = fopen (path, "wb");
  assert (file);
  assert (fputs (content, file) != EOF);
  assert (fclose (file) == 0);
}

static char *read_text_file (const char *path, size_t *length) {
  FILE *file = fopen (path, "rb");
  assert (file);
  assert (fseek (file, 0, SEEK_END) == 0);
  long size = ftell (file);
  assert (size >= 0);
  assert (fseek (file, 0, SEEK_SET) == 0);
  char *buffer = malloc ((size_t) size + 1);
  assert (buffer);
  size_t read = fread (buffer, 1, (size_t) size, file);
  buffer[read] = '\0';
  assert (fclose (file) == 0);
  if (length)
    *length = read;
  return buffer;
}

static unsigned count_directory_entries (const char *directory) {
  DIR *dir = opendir (directory);
  assert (dir);
  unsigned count = 0;
  struct dirent *entry;
  while ((entry = readdir (dir)))
    if (strcmp (entry->d_name, ".") && strcmp (entry->d_name, ".."))
      count++;
  assert (closedir (dir) == 0);
  return count;
}

static bool path_is_directory (const char *path) {
  struct stat buf;
  return stat (path, &buf) == 0 && S_ISDIR (buf.st_mode);
}

static void test_atomic_write_success (void) {
  char root[64];
  make_temp_directory (root, sizeof root);

  char target[256];
  snprintf (target, sizeof target, "%s/target.cnf", root);
  write_text_file (target, old_formula);

  char error[256] = {0};
  bool ok =
      kissat_atomic_write_file (target, write_string_callback,
                                (void *) new_formula, error, sizeof error);
  assert (ok);
  assert (!error[0]);

  size_t length;
  char *actual = read_text_file (target, &length);
  assert (length == strlen (new_formula));
  assert (!strcmp (actual, new_formula));
  free (actual);

  // The temporary generation is renamed, so the directory contains only
  // the target: no hidden or visible fragment remains.
  assert (count_directory_entries (root) == 1);

  // A previously non-existing target is created atomically as well.
  char created[256];
  snprintf (created, sizeof created, "%s/created.cnf", root);
  ok = kissat_atomic_write_file (created, write_string_callback,
                                 (void *) new_formula, error, sizeof error);
  assert (ok);
  assert (count_directory_entries (root) == 2);

  assert (unlink (target) == 0);
  assert (unlink (created) == 0);
  assert (rmdir (root) == 0);
}

static void test_atomic_write_callback_failure_preserves_old (void) {
  char root[64];
  make_temp_directory (root, sizeof root);

  char target[256];
  snprintf (target, sizeof target, "%s/target.cnf", root);
  write_text_file (target, old_formula);

  char error[256] = {0};
  bool ok = kissat_atomic_write_file (target, write_failing_callback, 0,
                                      error, sizeof error);
  assert (!ok);
  assert (error[0]);

  size_t length;
  char *actual = read_text_file (target, &length);
  assert (length == strlen (old_formula));
  assert (!strcmp (actual, old_formula));
  free (actual);

  // The failed temporary file must be removed; only the old target stays.
  assert (count_directory_entries (root) == 1);

  assert (unlink (target) == 0);
  assert (rmdir (root) == 0);
}

static void test_atomic_write_missing_directory_fails (void) {
  char root[64];
  make_temp_directory (root, sizeof root);

  char target[256];
  snprintf (target, sizeof target, "%s/no-such-dir/target.cnf", root);

  char error[256] = {0};
  bool ok =
      kissat_atomic_write_file (target, write_string_callback,
                                (void *) new_formula, error, sizeof error);
  assert (!ok);
  assert (error[0]);
  assert (strstr (error, "No such file or directory"));

  struct stat buf;
  assert (stat (target, &buf) != 0 && errno == ENOENT);
  assert (count_directory_entries (root) == 0);

  assert (rmdir (root) == 0);
}

static void test_atomic_write_readonly_directory_preserves_old (void) {
  if (geteuid () == 0) {
    tissat_warning ("skipping read-only directory atomic test as root");
    return;
  }

  char root[64];
  make_temp_directory (root, sizeof root);

  char directory[256], target[512];
  snprintf (directory, sizeof directory, "%s/readonly", root);
  assert (mkdir (directory, 0755) == 0);
  snprintf (target, sizeof target, "%s/target.cnf", directory);
  write_text_file (target, old_formula);

  assert (chmod (directory, 0555) == 0);

  char error[256] = {0};
  bool ok =
      kissat_atomic_write_file (target, write_string_callback,
                                (void *) new_formula, error, sizeof error);
  assert (!ok);
  assert (error[0]);

  size_t length;
  char *actual = read_text_file (target, &length);
  assert (length == strlen (old_formula));
  assert (!strcmp (actual, old_formula));
  free (actual);

  // Neither the temporary file nor any other fragment may be left behind.
  assert (count_directory_entries (directory) == 1);

  assert (chmod (directory, 0755) == 0);
  assert (unlink (target) == 0);
  assert (rmdir (directory) == 0);
  assert (rmdir (root) == 0);
}

static void test_atomic_write_target_is_directory_fails (void) {
  char root[64];
  make_temp_directory (root, sizeof root);

  char directory[256];
  snprintf (directory, sizeof directory, "%s/target-dir", root);
  assert (mkdir (directory, 0755) == 0);

  char error[256] = {0};
  bool ok =
      kissat_atomic_write_file (directory, write_string_callback,
                                (void *) new_formula, error, sizeof error);
  assert (!ok);
  assert (error[0]);
  assert (path_is_directory (directory));

  // The temporary file next to the directory target is cleaned up.
  assert (count_directory_entries (root) == 1);

  assert (rmdir (directory) == 0);
  assert (rmdir (root) == 0);
}

void tissat_schedule_atomic (void) {
  SCHEDULE_FUNCTION (test_atomic_write_success);
  SCHEDULE_FUNCTION (test_atomic_write_callback_failure_preserves_old);
  SCHEDULE_FUNCTION (test_atomic_write_missing_directory_fails);
  SCHEDULE_FUNCTION (test_atomic_write_readonly_directory_preserves_old);
  SCHEDULE_FUNCTION (test_atomic_write_target_is_directory_fails);
}
