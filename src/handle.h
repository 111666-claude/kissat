#ifndef _handle_h_INCLUDED
#define _handle_h_INCLUDED

#include <signal.h>

void kissat_init_signal_handler (void (*handler) (int));
void kissat_reset_signal_handler (void);

// Optional cleanup invoked from the signal trampoline after the installed
// application handler returned but before the signal is re-raised with the
// default disposition.  Used to remove a temporary file of an atomic rewrite
// when the process is cancelled while the temporary generation is open.
typedef void (*kissat_signal_cleanup_function) (void *state);

void kissat_set_signal_cleanup (kissat_signal_cleanup_function cleanup,
                               void *state);

void kissat_init_alarm (void (*handler) (void));
void kissat_reset_alarm (void);

#ifdef __MINGW32__
#define SIGNAL_SIGBUS
#else
#define SIGNAL_SIGBUS SIGNAL (SIGBUS)
#endif

#define SIGNALS \
  SIGNAL (SIGABRT) \
  SIGNAL_SIGBUS \
  SIGNAL (SIGINT) \
  SIGNAL (SIGSEGV) \
  SIGNAL (SIGTERM)

// clang-format off

static inline const char *
kissat_signal_name (int sig)
{
#define SIGNAL(SIG) \
  if (sig == SIG) return #SIG;
  SIGNALS
#undef SIGNAL
#ifndef __MINGW32__
  if (sig == SIGALRM)
    return "SIGALRM";
#endif
  return "SIGUNKNOWN";
}

// clang-format on

#endif
