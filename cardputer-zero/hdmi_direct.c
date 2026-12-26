/* The HDMI screen without a desktop in between. Small pictures go to the
 * display hardware, which enlarges them as it sends them out: nothing copies a
 * full-size picture, and one appears at the screen's next refresh. */
#define _GNU_SOURCE
#include "hdmi_view.h"
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int card = -1;
static uint32_t connector, crtc, plane, mode_blob;
static drmModeModeInfo mode;
static struct Frame { uint32_t handle, id, stride; size_t size; uint8_t *pixels; } frames[3];
static int frame_width, frame_height;
static int visible, pending; /* indexes into frames, or -1 */

/* Numbers that name the properties of one display object. */
enum { kFb, kCrtc, kSrcX, kSrcY, kSrcW, kSrcH, kX, kY, kW, kH, kPlaneProperties };
static const char *const plane_names[kPlaneProperties] = {"FB_ID", "CRTC_ID", "SRC_X", "SRC_Y", "SRC_W", "SRC_H",
  "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H"};
static uint32_t plane_property[kPlaneProperties];

static uint32_t property(uint32_t object, uint32_t type, const char *name, uint64_t *value) {
  uint32_t id = 0;
  drmModeObjectProperties *all = drmModeObjectGetProperties(card, object, type);
  for (uint32_t i = 0; all && !id && i < all->count_props; ++i) {
    drmModePropertyRes *p = drmModeGetProperty(card, all->props[i]);
    if (p && !strcmp(p->name, name)) {
      id = p->prop_id;
      if (value) *value = all->prop_values[i];
    }
    drmModeFreeProperty(p);
  }
  drmModeFreeObjectProperties(all);
  return id;
}
static bool say(const char *what) {
  printf("HDMI: directly: %s: %s\n", what, strerror(errno));
  return false;
}
static bool find_screen(void) {
  drmModeRes *all = drmModeGetResources(card);
  if (!all) return say("no screens");
  drmModeConnector *c = NULL;
  for (int i = 0; i < all->count_connectors && !c; ++i) {
    c = drmModeGetConnector(card, all->connectors[i]);
    if (c && c->connection == DRM_MODE_CONNECTED && c->count_modes &&
        (c->connector_type == DRM_MODE_CONNECTOR_HDMIA || c->connector_type == DRM_MODE_CONNECTOR_HDMIB ||
         getenv("SMW_HDMI_ANY"))) break;
    drmModeFreeConnector(c);
    c = NULL;
  }
  if (!c) { drmModeFreeResources(all); return say("no HDMI screen"); }
  connector = c->connector_id;
  /* Keep the mode it has: changing it blanks the screen and its sound. */
  uint64_t used = 0;
  property(connector, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", &used);
  crtc = (uint32_t)used;
  drmModeCrtc *now = crtc ? drmModeGetCrtc(card, crtc) : NULL;
  if (now && now->mode_valid) mode = now->mode;
  else {
    mode = c->modes[0];
    for (int i = 0; i < c->count_modes; ++i)
      if (c->modes[i].type & DRM_MODE_TYPE_PREFERRED) { mode = c->modes[i]; break; }
  }
  drmModeFreeCrtc(now);
  for (int i = 0; i < c->count_encoders && !crtc; ++i) {
    drmModeEncoder *e = drmModeGetEncoder(card, c->encoders[i]);
    for (int k = 0; e && k < all->count_crtcs && !crtc; ++k)
      if (e->possible_crtcs & 1u << k) crtc = all->crtcs[k];
    drmModeFreeEncoder(e);
  }
  int index = -1;
  for (int k = 0; k < all->count_crtcs; ++k) if (all->crtcs[k] == crtc) index = k;
  drmModeFreeConnector(c);
  drmModeFreeResources(all);
  if (index < 0) return say("nothing drives the screen");
  plane = 0;
  drmModePlaneRes *planes = drmModeGetPlaneResources(card);
  for (uint32_t i = 0; planes && i < planes->count_planes && !plane; ++i) {
    drmModePlane *p = drmModeGetPlane(card, planes->planes[i]);
    uint64_t type = 0;
    if (p && p->possible_crtcs & 1u << index &&
        property(p->plane_id, DRM_MODE_OBJECT_PLANE, "type", &type) && type == DRM_PLANE_TYPE_PRIMARY)
      plane = p->plane_id;
    drmModeFreePlane(p);
  }
  drmModeFreePlaneResources(planes);
  if (!plane) return say("no layer for pictures");
  for (int i = 0; i < kPlaneProperties; ++i)
    if (!(plane_property[i] = property(plane, DRM_MODE_OBJECT_PLANE, plane_names[i], NULL)))
      return say(plane_names[i]);
  return true;
}
static void free_frames(void) {
  for (int i = 0; i < 3; ++i) {
    struct Frame *f = &frames[i];
    if (f->pixels) munmap(f->pixels, f->size);
    if (f->id) drmModeRmFB(card, f->id);
    if (f->handle) {
      struct drm_mode_destroy_dumb gone = {.handle = f->handle};
      drmIoctl(card, DRM_IOCTL_MODE_DESTROY_DUMB, &gone);
    }
  }
  memset(frames, 0, sizeof(frames));
  frame_width = frame_height = 0;
  visible = pending = -1;
}
static bool make_frames(int width, int height) {
  free_frames();
  for (int i = 0; i < 3; ++i) {
    struct Frame *f = &frames[i];
    struct drm_mode_create_dumb made = {.width = width, .height = height, .bpp = 32};
    if (drmIoctl(card, DRM_IOCTL_MODE_CREATE_DUMB, &made)) return say("no memory for pictures");
    f->handle = made.handle;
    f->stride = made.pitch;
    f->size = made.size;
    const uint32_t handles[4] = {made.handle}, strides[4] = {made.pitch}, offsets[4] = {0};
    struct drm_mode_map_dumb where = {.handle = made.handle};
    if (drmModeAddFB2(card, width, height, DRM_FORMAT_XRGB8888, handles, strides, offsets, &f->id, 0) ||
        drmIoctl(card, DRM_IOCTL_MODE_MAP_DUMB, &where)) return say("no picture buffer");
    void *map = mmap(NULL, f->size, PROT_READ | PROT_WRITE, MAP_SHARED, card, where.offset);
    if (map == MAP_FAILED) return say("no picture buffer");
    f->pixels = map;
  }
  frame_width = width;
  frame_height = height;
  return true;
}
/* Everything another program left on the screen, switched off. */
static void clear_layers(drmModeAtomicReq *request) {
  drmModePlaneRes *planes = drmModeGetPlaneResources(card);
  for (uint32_t i = 0; planes && i < planes->count_planes; ++i) {
    drmModePlane *p = drmModeGetPlane(card, planes->planes[i]);
    if (p && p->crtc_id == crtc && p->plane_id != plane) {
      drmModeAtomicAddProperty(request, p->plane_id, plane_property[kFb], 0);
      drmModeAtomicAddProperty(request, p->plane_id, plane_property[kCrtc], 0);
    }
    drmModeFreePlane(p);
  }
  drmModeFreePlaneResources(planes);
}
static bool present(int index, Area area, bool first) {
  drmModeAtomicReq *request = drmModeAtomicAlloc();
  if (!request) return false;
  const uint64_t values[kPlaneProperties] = {frames[index].id, crtc, 0, 0, (uint64_t)frame_width << 16,
    (uint64_t)frame_height << 16, (uint64_t)area.x, (uint64_t)area.y, (uint64_t)area.width, (uint64_t)area.height};
  for (int i = 0; i < kPlaneProperties; ++i)
    drmModeAtomicAddProperty(request, plane, plane_property[i], values[i]);
  uint32_t flags = DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_NONBLOCK;
  if (first) {
    clear_layers(request);
    if (!mode_blob) drmModeCreatePropertyBlob(card, &mode, sizeof(mode), &mode_blob);
    drmModeAtomicAddProperty(request, connector, property(connector, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", NULL), crtc);
    drmModeAtomicAddProperty(request, crtc, property(crtc, DRM_MODE_OBJECT_CRTC, "MODE_ID", NULL), mode_blob);
    drmModeAtomicAddProperty(request, crtc, property(crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE", NULL), 1);
    flags = DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_ALLOW_MODESET;
  }
  const int error = drmModeAtomicCommit(card, request, flags, NULL);
  drmModeAtomicFree(request);
  if (error) return say("the screen refused a picture");
  pending = index;
  return true;
}
static void flipped(int fd, unsigned sequence, unsigned seconds, unsigned micro, unsigned id, void *data) {
  (void)fd; (void)sequence; (void)seconds; (void)micro; (void)id; (void)data;
  visible = pending;
  pending = -1;
}
/* Waits a moment for the picture on its way to appear. */
static void listen(int milliseconds) {
  static drmEventContext events = {.version = 3, .page_flip_handler2 = flipped};
  struct pollfd p = {card, POLLIN, 0};
  if (poll(&p, 1, milliseconds) > 0) drmHandleEvent(card, &events);
}

/* "take" pauses the desktop, "give" brings it back. */
static bool screen_script(const char *what) {
  char program[512];
  if (!OwnFile("hdmi-screen.sh", program, sizeof(program))) return false;
  fflush(stdout);
  const pid_t child = fork();
  if (!child) {
    setsid(); /* the screen has to come back even if the game's processes are ended */
    execl("/bin/sh", "sh", program, what, (char *)NULL);
    _exit(127);
  }
  int status = 1;
  while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR) {}
  return child > 0 && status == 0;
}
static bool open_card(void) {
  char path[32];
  const char *number = getenv("SDL_KMSDRM_DEVICE_INDEX");
  snprintf(path, sizeof(path), "/dev/dri/card%d", number ? atoi(number) : 0);
  /* The desktop takes a moment to let go. The first to open it then owns it. */
  for (int tries = 0; tries < 40; ++tries) {
    card = open(path, O_RDWR | O_CLOEXEC);
    if (card < 0) return say(path);
    if (drmIsMaster(card) || !drmSetMaster(card)) break;
    close(card);
    card = -1;
    usleep(50000);
  }
  if (card < 0) {
    errno = EBUSY;
    return say("the desktop keeps the screen");
  }
  if (drmSetClientCap(card, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) || drmSetClientCap(card, DRM_CLIENT_CAP_ATOMIC, 1))
    return say("the display driver is too old");
  return true;
}
static void close_card(void) {
  if (card < 0) return;
  for (int i = 0; i < 20 && pending >= 0; ++i) listen(10);
  free_frames();
  if (mode_blob) drmModeDestroyPropertyBlob(card, mode_blob);
  mode_blob = 0;
  drmDropMaster(card);
  close(card);
  card = -1;
}

bool RunDirect(SecondScreenShared *s, bool desktop) {
  const uint32_t started = atomic_load(&s->wanted);
  visible = pending = -1;
  if (desktop && !screen_script("take")) return false;
  bool good = open_card() && find_screen();
  /* Pictures do not arrive evenly. Two in one refresh are shown one after the
   * other, rather than skipping one: `ready` is drawn, the next waits with the
   * game. That is a refresh late, so when it lasts, one is skipped after all. */
  int ready = -1, behind = 0;
  bool waiting = false, first = true, announced = false;
  unsigned shown = 0, skipped = 0;
  uint32_t last_number = 0;
  struct timespec since, now;
  clock_gettime(CLOCK_MONOTONIC, &since);
  if (good) printf("HDMI: directly, %dx%d at %d\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);
  Area area = {0, 0, 0, 0}, last = area;
  while (good && GameWaits(s) && atomic_load(&s->wanted) == started && !atomic_load(&s->windowed)) {
    FollowSound(s);
    if (ready < 0 && !waiting) waiting = TakePicture(s);
    const int w = (int)s->pictures[s->front].width, h = (int)s->pictures[s->front].height;
    if (waiting && (w <= 0 || h <= 0 || w > kSecondScreenMaxWidth || h > kSecondScreenMaxHeight)) waiting = false;
    if (waiting) {
      const int times = w <= kSecondScreenMaxWidth / 2 ? 2 : 1;
      const bool fits = frame_width == w * times && frame_height == h * times;
      if (!fits && pending < 0) {
        good = first = make_frames(w * times, h * times);
        if (!good) break;
      }
      if (fits || pending < 0) {
        for (int i = 0; i < 3 && ready < 0; ++i) if (i != visible && i != pending) ready = i;
        EnlargePicture(s, frames[ready].pixels, frames[ready].stride, times);
        area = FitPicture(s, mode.hdisplay, mode.vdisplay);
        const uint32_t number = s->pictures[s->front].number;
        if (shown) skipped += number - last_number - 1;
        last_number = number;
        waiting = false;
      }
    }
    if (pending < 0 && ready >= 0) {
      first |= memcmp(&area, &last, sizeof(area)) != 0;
      if (!(good = present(ready, area, first))) break;
      last = area;
      first = false;
      ready = -1;
      ++shown;
      atomic_fetch_add(&s->shown, 1);
      behind = atomic_load(&s->middle) & kSecondScreenFresh ? behind + 1 : 0;
      if (behind > 15) {
        TakePicture(s);
        behind = 0;
      }
    }
    if (pending >= 0) listen(2);
    else usleep(1000);
    if (visible >= 0 && !announced) {
      announced = true;
      atomic_store(&s->showing, started);
    }
  }
  close_card();
  if (desktop) screen_script("give");
  clock_gettime(CLOCK_MONOTONIC, &now);
  const double seconds = now.tv_sec - since.tv_sec + (now.tv_nsec - since.tv_nsec) / 1e9;
  if (shown) printf("HDMI: %u pictures, %.1f a second, %u skipped\n", shown, shown / (seconds > 0 ? seconds : 1), skipped);
  return good;
}
