// Lets a game controller work the CardputerZero's launcher, and other programs
// that only know the keyboard. Its presses are added to the built-in keyboard's
// own events, so nothing else has to change. It stays quiet while a program,
// such as a game, reads the controller itself; then the Home button ends that
// program, if the launcher started it.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define KEYBOARD "/dev/input/by-path/platform-3f804000.i2c-event"
enum { kPads = 4, kUp = 0, kDown, kLeft, kRight, kOk, kBack, kActions };
static const int keys[kActions] = {KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ENTER, KEY_ESC};

typedef struct { int middle, reach; } Axis;
typedef struct {
  int fd;
  char path[300], js[300];
  bool nintendo; // A is the right button, not the lower one
  int start;
  Axis x, y;
  unsigned from[3]; // what the buttons, the cross and the stick hold down, as bits
  unsigned down;    // the keys this pad holds down
} Pad;
static Pad pads[kPads];
static int keyboard = -1;
static char reader[300]; // the /proc entry of the program that last had a pad open

static bool has(const unsigned long *bits, int n) {
  return bits[n / (8 * sizeof(long))] >> (n % (8 * sizeof(long))) & 1;
}
static void send_key(int key, int value) {
  if (keyboard < 0) keyboard = open(KEYBOARD, O_WRONLY | O_CLOEXEC);
  struct input_event e[2] = {{.type = EV_KEY, .code = (unsigned short)key, .value = value}, {.type = EV_SYN}};
  if (keyboard >= 0 && write(keyboard, e, sizeof(e)) < 0 && errno == ENODEV) {
    close(keyboard);
    keyboard = -1;
  }
}
static bool leads_to(const char *entry, const Pad *p) {
  char to[300];
  const ssize_t n = readlink(entry, to, sizeof(to) - 1);
  if (n <= 0) return false;
  to[n] = 0;
  return !strcmp(to, p->path) || (p->js[0] && !strcmp(to, p->js));
}
static bool in_use(const Pad *p) {
  if (reader[0] && leads_to(reader, p)) return true; // the usual case in a game: one look
  reader[0] = 0;
  DIR *proc = opendir("/proc");
  if (!proc) return false;
  const int self = getpid();
  for (struct dirent *d; !reader[0] && (d = readdir(proc));) {
    const int pid = atoi(d->d_name);
    if (pid <= 0 || pid == self) continue;
    char dir[64];
    snprintf(dir, sizeof(dir), "/proc/%d/fd", pid);
    DIR *fds = opendir(dir);
    if (!fds) continue;
    for (struct dirent *f; (f = readdir(fds));) {
      char entry[300];
      if (snprintf(entry, sizeof(entry), "%s/%s", dir, f->d_name) >= (int)sizeof(entry)) continue;
      if (leads_to(entry, p)) {
        strcpy(reader, entry);
        break;
      }
    }
    closedir(fds);
  }
  closedir(proc);
  return reader[0] != 0;
}
static void set(Pad *p, int source, int action, bool on) {
  if (on) p->from[source] |= 1u << action;
  else p->from[source] &= ~(1u << action);
}
static bool from_launcher(int pid) {
  for (int i = 0; i < 16 && pid > 1; ++i) {
    char path[64], line[512];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *f = fopen(path, "re");
    if (!f) return false;
    const bool got = fgets(line, sizeof(line), f) != NULL;
    fclose(f);
    char *rest = got ? strrchr(line, ')') : NULL; // a name may hold anything
    if (!rest || sscanf(rest + 1, " %*c %d", &pid) != 1) return false;
    char exe[300];
    snprintf(path, sizeof(path), "/proc/%d/exe", pid);
    const ssize_t n = readlink(path, exe, sizeof(exe) - 1);
    if (n <= 0) continue;
    exe[n] = 0;
    if (strstr(exe, "M5CardputerZero-APPLaunch")) return true;
  }
  return false;
}
// Games save and close on SIGTERM, as when their window is closed.
static void home(Pad *p, bool on) {
  if (!on || !in_use(p)) {
    set(p, 0, kBack, on);
    return;
  }
  const int pid = atoi(reader + strlen("/proc/"));
  if (from_launcher(pid)) {
    printf("home button: closing program %d\n", pid);
    kill(pid, SIGTERM);
  }
}
static void update(Pad *p) {
  const unsigned want = p->from[0] | p->from[1] | p->from[2];
  unsigned pressed = want & ~p->down;
  static unsigned seen[kPads]; // not again for a button that was ignored
  unsigned *before = &seen[p - pads];
  pressed &= ~*before;
  *before = want;
  if (pressed && in_use(p)) pressed = 0;
  for (int i = 0; i < kActions; ++i) {
    if (p->down >> i & 1 && !(want >> i & 1)) send_key(keys[i], 0), p->down &= ~(1u << i);
    if (pressed >> i & 1) send_key(keys[i], 1), p->down |= 1u << i;
  }
}
static void stick(Pad *p, Axis a, int value, int low, int high) {
  if (!a.reach) return;
  const int part = (value - a.middle) * 100 / a.reach;
  // Held until well back, so that it does not flutter.
  set(p, 2, low, part < (p->from[2] >> low & 1 ? -35 : -60));
  set(p, 2, high, part > (p->from[2] >> high & 1 ? 35 : 60));
}
static void event(Pad *p, const struct input_event *e) {
  if (e->type == EV_KEY && e->value != 2) {
    if (e->code == p->start) set(p, 0, kOk, e->value);
    switch (e->code) {
    case BTN_SOUTH: set(p, 0, p->nintendo ? kBack : kOk, e->value); break;
    case BTN_EAST: set(p, 0, p->nintendo ? kOk : kBack, e->value); break;
    case BTN_MODE: case KEY_HOMEPAGE: case KEY_MENU: home(p, e->value); break;
    case BTN_DPAD_UP: set(p, 0, kUp, e->value); break;
    case BTN_DPAD_DOWN: set(p, 0, kDown, e->value); break;
    case BTN_DPAD_LEFT: set(p, 0, kLeft, e->value); break;
    case BTN_DPAD_RIGHT: set(p, 0, kRight, e->value); break;
    }
  } else if (e->type == EV_ABS) {
    switch (e->code) {
    case ABS_HAT0X: set(p, 1, kLeft, e->value < 0), set(p, 1, kRight, e->value > 0); break;
    case ABS_HAT0Y: set(p, 1, kUp, e->value < 0), set(p, 1, kDown, e->value > 0); break;
    case ABS_X: stick(p, p->x, e->value, kLeft, kRight); break;
    case ABS_Y: stick(p, p->y, e->value, kUp, kDown); break;
    }
  } else if (e->type == EV_SYN && e->code == SYN_REPORT) update(p);
}
static void drop(Pad *p) {
  memset(p->from, 0, sizeof(p->from));
  update(p); // lets go of its keys
  close(p->fd);
  p->fd = -1;
  printf("controller gone\n");
}
static Axis axis(int fd, int code) {
  struct input_absinfo a;
  if (ioctl(fd, EVIOCGABS(code), &a) || a.maximum <= a.minimum) return (Axis){0, 0};
  return (Axis){a.minimum + (a.maximum - a.minimum) / 2, (a.maximum - a.minimum) / 2};
}
static void find_js(Pad *p, const char *event_name) {
  char dir[300];
  p->js[0] = 0;
  snprintf(dir, sizeof(dir), "/sys/class/input/%s/device", event_name);
  DIR *d = opendir(dir);
  if (!d) return;
  for (struct dirent *e; (e = readdir(d));)
    if (!strncmp(e->d_name, "js", 2)) snprintf(p->js, sizeof(p->js), "/dev/input/%.200s", e->d_name);
  closedir(d);
}
static void look(void) {
  DIR *d = opendir("/dev/input");
  if (!d) return;
  for (struct dirent *e; (e = readdir(d));) {
    if (strncmp(e->d_name, "event", 5)) continue;
    char path[300];
    snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
    Pad *p = NULL;
    bool known = false;
    for (int i = 0; i < kPads; ++i) {
      if (pads[i].fd >= 0 && !strcmp(pads[i].path, path)) known = true;
      if (pads[i].fd < 0 && !p) p = &pads[i];
    }
    if (known || !p) continue;
    const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) continue;
    unsigned long bits[KEY_CNT / (8 * sizeof(long)) + 1] = {0};
    char name[128] = "";
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0 || !has(bits, BTN_SOUTH)) {
      close(fd);
      continue;
    }
    ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
    memset(p, 0, sizeof(*p));
    p->fd = fd;
    strcpy(p->path, path);
    find_js(p, e->d_name);
    // An 8BitDo in its own mode sends the first button for A; as an Xbox pad or
    // from Nintendo it goes by position, where A is the right one.
    struct input_id id = {0};
    ioctl(fd, EVIOCGID, &id);
    p->nintendo = id.vendor == 0x057e || (id.vendor == 0x045e && strcasestr(name, "8bitdo"));
    // Over Bluetooth an Xbox-type pad only numbers its buttons; Start is the eighth.
    p->start = has(bits, BTN_START) ? BTN_START : BTN_SOUTH + 7;
    p->x = axis(fd, ABS_X);
    p->y = axis(fd, ABS_Y);
    printf("controller %s: %s\n", path, name);
  }
  closedir(d);
}
int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  for (int i = 0; i < kPads; ++i) pads[i].fd = -1;
  const int watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  // The rights to a new device come a moment after it.
  if (watch < 0 || inotify_add_watch(watch, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) {
    perror("/dev/input");
    return 1;
  }
  look();
  for (;;) {
    struct pollfd wait[kPads + 1];
    for (int i = 0; i < kPads; ++i) wait[i] = (struct pollfd){pads[i].fd, POLLIN, 0};
    wait[kPads] = (struct pollfd){watch, POLLIN, 0};
    if (poll(wait, kPads + 1, -1) < 0 && errno != EINTR) return 1;
    for (int i = 0; i < kPads; ++i) {
      if (pads[i].fd < 0 || !wait[i].revents) continue;
      struct input_event e[32];
      const ssize_t n = read(pads[i].fd, e, sizeof(e));
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
      if (n <= 0) {
        drop(&pads[i]);
        continue;
      }
      for (size_t j = 0; j < (size_t)n / sizeof(*e); ++j) event(&pads[i], &e[j]);
    }
    if (wait[kPads].revents) {
      char skip[4096];
      while (read(watch, skip, sizeof(skip)) > 0) {}
      look();
    }
  }
}
