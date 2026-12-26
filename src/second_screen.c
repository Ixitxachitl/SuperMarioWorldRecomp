#define _GNU_SOURCE
#include "second_screen.h"
#include "snes_osd.h"
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
enum { kPanel, kHdmi, kBoth };
static int mode;             /* the game thread's */
static pid_t helper;
static int memory = -1, countdown, stuck;
static uint32_t last_shown;
static bool announced;
static char connector[288];  /* its directory */
static SecondScreenShared *shared;
/* What the drawing thread reads. */
static _Atomic bool sending, alone;

static bool connected(const char *directory) {
  char path[320], status[32] = "";
  snprintf(path, sizeof(path), "%s/status", directory);
  FILE *f = fopen(path, "r");
  if (!f) return false;
  const bool read = fgets(status, sizeof(status), f) != NULL;
  fclose(f);
  return read && !strncmp(status, "connected", 9);
}
static bool find_connector(void) {
  const char *root = getenv("DRM_ROOT");
  if (!root) root = "/sys/class/drm";
  DIR *d = opendir(root);
  if (!d) return false;
  bool found = false;
  struct dirent *e;
  while (!found && (e = readdir(d))) {
    if (strncmp(e->d_name, "card", 4) || !strstr(e->d_name, "-HDMI")) continue;
    if (snprintf(connector, sizeof(connector), "%s/%s", root, e->d_name) >= (int)sizeof(connector)) continue;
    found = connected(connector);
  }
  closedir(d);
  return found;
}
static void send_to(int wanted) {
  mode = wanted;
  atomic_store(&sending, wanted != kPanel);
  atomic_store(&alone, false); /* until HDMI shows something */
}
static bool helper_gone(void) {
  if (!helper) return true;
  int status;
  if (waitpid(helper, &status, WNOHANG) != helper) return false;
  helper = 0;
  return true;
}
/* Waits a moment for a helper told to stop, then ends it. */
static void stop_helper(void) {
  if (!helper) return;
  atomic_store(&shared->stop, 1);
  for (int i = 0; i < 100 && !helper_gone(); ++i) usleep(5000);
  if (helper) {
    kill(helper, SIGKILL);
    waitpid(helper, NULL, 0);
    helper = 0;
  }
}
static bool start_helper(void) {
  static bool registered;
  if (!shared) {
    /* Above 3, so that the helper's copy is a new descriptor. */
    const int first = memfd_create("second-screen", MFD_CLOEXEC);
    if (first < 0) return false;
    memory = fcntl(first, F_DUPFD_CLOEXEC, 10);
    close(first);
    if (memory < 0 || ftruncate(memory, kSecondScreenSize)) return false;
    void *map = mmap(NULL, kSecondScreenSize, PROT_READ | PROT_WRITE, MAP_SHARED, memory, 0);
    if (map == MAP_FAILED) return false;
    shared = map;
    shared->back = 0;
    atomic_store(&shared->middle, 1);
    shared->front = 2;
  }
  if (!registered) registered = !atexit(stop_helper);
  atomic_store(&shared->stop, 0);
  atomic_store(&shared->state, kSecondScreen_Opening);

  char program[512];
  ssize_t length = readlink("/proc/self/exe", program, sizeof(program) - 16);
  if (length <= 0) return false;
  program[length] = 0;
  char *slash = strrchr(program, '/');
  strcpy(slash ? slash + 1 : program, "smw-hdmi");
  /* The game's own SDL settings are about the panel. */
  size_t count = 0, kept = 0;
  while (environ[count]) ++count;
  char **environment = calloc(count + 2, sizeof(*environment)), card[64];
  if (!environment) return false;
  for (size_t i = 0; i < count; ++i)
    if (strncmp(environ[i], "SDL_VIDEO", 9) && strncmp(environ[i], "SDL_KMSDRM", 10))
      environment[kept++] = environ[i];
  snprintf(card, sizeof(card), "SDL_KMSDRM_DEVICE_INDEX=%d", atoi(strrchr(connector, '/') + 5));
  environment[kept++] = card;
  char *arguments[] = {program, "3", NULL};
  posix_spawn_file_actions_t files;
  posix_spawnattr_t options;
  posix_spawn_file_actions_init(&files);
  posix_spawnattr_init(&options);
  posix_spawn_file_actions_adddup2(&files, memory, 3); /* the copy stays open there */
  /* A session of its own keeps SDL there off the terminal the game uses. */
  posix_spawnattr_setflags(&options, POSIX_SPAWN_SETSID);
  const int error = posix_spawn(&helper, program, &files, &options, arguments, environment);
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&options);
  free(environment);
  if (error) {
    helper = 0;
    fprintf(stderr, "HDMI: cannot start %s: %s\n", program, strerror(error));
  }
  return !error;
}

static void next_screen(void) {
  if (mode == kBoth) {
    send_to(kHdmi);
    announced = false;
    return;
  }
  if (mode == kHdmi) {
    send_to(kPanel);
    atomic_store(&shared->stop, 1);
    snes_osd_push("Screen: built-in", 1500);
    return;
  }
  if (!find_connector()) {
    snes_osd_push("No HDMI screen found", 2500);
    return;
  }
  stop_helper();
  if (!start_helper()) {
    snes_osd_push("HDMI did not start", 2500);
    return;
  }
  countdown = stuck = 0;
  announced = false;
  send_to(kBoth); /* first, so that the panel stays on while HDMI opens */
  snes_osd_push("Opening HDMI...", 1500);
}
bool SecondScreenKey(int key) {
  if (key == 'h') {
    next_screen();
    return true;
  }
  if (key == 'f' && mode != kPanel) {
    const uint32_t windowed = !atomic_load(&shared->windowed);
    atomic_store(&shared->windowed, windowed);
    snes_osd_push(windowed ? "HDMI: window" : "HDMI: full screen", 1500);
    return true;
  }
  return false;
}
void SecondScreenPoll(void) {
  if (mode == kPanel) {
    if (helper) (void)helper_gone();
    return;
  }
  const bool showing = atomic_load(&shared->state) == kSecondScreen_Showing;
  atomic_store(&alone, mode == kHdmi && showing);
  if (showing && !announced) {
    announced = true;
    snes_osd_push(mode == kHdmi ? "Screen: HDMI" : "Screen: both", 1500);
  }
  if (--countdown > 0) return;
  countdown = 30;
  /* Without this a sleeping monitor would leave both screens dark. */
  const uint32_t shown = atomic_load(&shared->shown);
  stuck = shown == last_shown ? stuck + 1 : 0;
  last_shown = shown;
  if (helper_gone() || !connected(connector) || stuck > (showing ? 4 : 20)) {
    send_to(kPanel);
    if (helper) atomic_store(&shared->stop, 1);
    snes_osd_push(showing ? "HDMI stopped" : "HDMI did not open", 2500);
  }
}
bool SecondScreenPicture(const uint8_t *pixels, int width, int height,
                         int aspect_width, int aspect_height) {
  if (!atomic_load(&sending)) return true;
  if (width > 0 && height > 0 && width <= kSecondScreenMaxWidth && height <= kSecondScreenMaxHeight) {
    const uint32_t buffer = shared->back;
    memcpy(SecondScreenPixels(shared, buffer), pixels, (size_t)width * height * 4);
    shared->pictures[buffer].width = width;
    shared->pictures[buffer].height = height;
    shared->pictures[buffer].aspect_width = aspect_width;
    shared->pictures[buffer].aspect_height = aspect_height;
    shared->back = atomic_exchange(&shared->middle, buffer | kSecondScreenFresh) & 3;
  }
  return !atomic_load(&alone);
}
