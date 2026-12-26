/* SMW_PROFILE=FILE: notes where the game thread is every few milliseconds of
 * its own work and writes it to FILE at the end, one line each: place, caller,
 * frame, and the game's own address if it was in code that is not converted.
 * run-test.sh sums it up. */
#define _GNU_SOURCE
#include "profile.h"
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef sigev_notify_thread_id
#define sigev_notify_thread_id _sigev_un._tid
#endif
extern const char __executable_start[];
extern uint32_t g_interp_wlog_pc24; /* 0 outside code that is not converted */
static struct { uintptr_t at, from; uint32_t frame, game; } samples[1 << 17];
static uint32_t frame;
static volatile unsigned count;
static timer_t timer;

static void sample(int signal, siginfo_t *info, void *context) {
  (void)signal, (void)info;
  const ucontext_t *u = context;
  if (count == sizeof(samples) / sizeof(samples[0])) return;
  samples[count].frame = frame;
  samples[count].game = g_interp_wlog_pc24;
#if defined(__aarch64__)
  samples[count].at = u->uc_mcontext.pc;
  samples[count++].from = u->uc_mcontext.regs[30];
#elif defined(__x86_64__)
  samples[count++].at = u->uc_mcontext.gregs[REG_RIP];
#endif
}
static void finish(void) {
  timer_delete(timer);
  FILE *f = fopen(getenv("SMW_PROFILE"), "w");
  if (!f) return;
  for (unsigned i = 0; i < count; i++)
    fprintf(f, "%llx %llx %u %06x\n", (unsigned long long)(samples[i].at - (uintptr_t)__executable_start),
            (unsigned long long)(samples[i].from - (uintptr_t)__executable_start), samples[i].frame, samples[i].game);
  fclose(f);
}
void profile_frame(void) { frame++; }
void profile_start(void) {
  const char *path = getenv("SMW_PROFILE");
  if (!path || !*path) return;
  struct sigaction action = {.sa_sigaction = sample, .sa_flags = SA_SIGINFO | SA_RESTART};
  struct sigevent event = {.sigev_notify = SIGEV_THREAD_ID, .sigev_signo = SIGPROF};
  event.sigev_notify_thread_id = (int)syscall(SYS_gettid);
  const struct itimerspec every = {{0, 2000000}, {0, 2000000}};
  if (sigaction(SIGPROF, &action, NULL) || timer_create(CLOCK_THREAD_CPUTIME_ID, &event, &timer) ||
      timer_settime(timer, 0, &every, NULL)) {
    perror("SMW_PROFILE");
    return;
  }
  atexit(finish);
}
