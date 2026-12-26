/* A window on a Wayland desktop. It hands the desktop small pictures in plain
 * memory, and the desktop enlarges them. So it needs no graphics context: those
 * take seconds to start on a CardputerZero, and full-size buffers use up the
 * little memory its display hardware can reach. */
#define _GNU_SOURCE
#include "hdmi_view.h"
#include "wayland/viewporter.h"
#include "wayland/xdg-decoration-unstable-v1.h"
#include "wayland/xdg-shell.h"
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct xdg_wm_base *shell;
static struct wp_viewporter *viewporter;
static struct zxdg_decoration_manager_v1 *decorations;
static struct Output { struct wl_output *output; int width, height; } outputs[8], *chosen;
static int output_count;

/* The window is black, with the picture on top as a surface of its own. */
static struct wl_surface *surface, *picture;
static struct wl_subsurface *place;
static struct wp_viewport *surface_view, *picture_view;
static struct xdg_surface *role;
static struct xdg_toplevel *window;
static struct zxdg_toplevel_decoration_v1 *decoration;
static struct wl_callback *frame;
static struct wl_buffer *black;
static int width, height, offered_width, offered_height;
static bool configured, resized, fullscreen, closed;

static struct Buffer { struct wl_buffer *buffer; uint32_t *pixels; bool busy; } buffers[3];
static void *memory;
static size_t memory_size;
static int buffer_width, buffer_height;

static void output_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t rate) {
  struct Output *output = data;
  (void)o; (void)rate;
  if (flags & WL_OUTPUT_MODE_CURRENT) { output->width = w; output->height = h; }
}
static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t w, int32_t h,
                            int32_t s, const char *make, const char *model, int32_t t) {
  (void)d; (void)o; (void)x; (void)y; (void)w; (void)h; (void)s; (void)make; (void)model; (void)t;
}
static const struct wl_output_listener output_events = {.geometry = output_geometry, .mode = output_mode};

static void shell_ping(void *d, struct xdg_wm_base *s, uint32_t serial) { (void)d; xdg_wm_base_pong(s, serial); }
static const struct xdg_wm_base_listener shell_events = {.ping = shell_ping};

/* No pointer over a full-screen game. */
static void pointer_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
                          wl_fixed_t x, wl_fixed_t y) {
  (void)d; (void)s; (void)x; (void)y;
  if (fullscreen) wl_pointer_set_cursor(p, serial, NULL, 0, 0);
}
static void pointer_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f) { (void)d; (void)p; (void)s; (void)f; }
static void pointer_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)t; (void)x; (void)y; }
static void pointer_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) { (void)d; (void)p; (void)s; (void)t; (void)b; (void)st; }
static void pointer_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { (void)d; (void)p; (void)t; (void)a; (void)v; }
static const struct wl_pointer_listener pointer_events = {.enter = pointer_enter, .leave = pointer_leave,
  .motion = pointer_motion, .button = pointer_button, .axis = pointer_axis};
static void seat_can(void *d, struct wl_seat *s, uint32_t what) {
  (void)d;
  if ((what & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
    pointer = wl_seat_get_pointer(s);
    wl_pointer_add_listener(pointer, &pointer_events, NULL);
  } else if (!(what & WL_SEAT_CAPABILITY_POINTER) && pointer) {
    wl_pointer_destroy(pointer);
    pointer = NULL;
  }
}
static const struct wl_seat_listener seat_events = {.capabilities = seat_can};

static void found(void *d, struct wl_registry *r, uint32_t name, const char *what, uint32_t version) {
  (void)d; (void)version;
#define IS(x) !strcmp(what, x##_interface.name)
#define BIND(x) wl_registry_bind(r, name, &x##_interface, 1)
  if (IS(wl_compositor)) compositor = BIND(wl_compositor);
  else if (IS(wl_subcompositor)) subcompositor = BIND(wl_subcompositor);
  else if (IS(wl_shm)) shm = BIND(wl_shm);
  else if (IS(wp_viewporter)) viewporter = BIND(wp_viewporter);
  else if (IS(zxdg_decoration_manager_v1)) decorations = BIND(zxdg_decoration_manager_v1);
  else if (IS(xdg_wm_base)) {
    shell = BIND(xdg_wm_base);
    xdg_wm_base_add_listener(shell, &shell_events, NULL);
  } else if (IS(wl_seat) && !seat) {
    seat = BIND(wl_seat);
    wl_seat_add_listener(seat, &seat_events, NULL);
  } else if (IS(wl_output) && output_count < 8) {
    struct Output *o = &outputs[output_count++];
    o->output = BIND(wl_output);
    wl_output_add_listener(o->output, &output_events, o);
  }
}
static void lost(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener registry_events = {.global = found, .global_remove = lost};

/* The game's service is not told about the desktop. Its socket is there all
 * the same, perhaps next to one left by a desktop that has ended. */
static struct wl_display *find_desktop(void) {
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  struct wl_display *d = getenv("WAYLAND_DISPLAY") ? wl_display_connect(NULL) : NULL;
  DIR *directory = !d && runtime ? opendir(runtime) : NULL;
  struct dirent *e;
  while (directory && !d && (e = readdir(directory)))
    if (!strncmp(e->d_name, "wayland-", 8) && !strstr(e->d_name, ".lock")) d = wl_display_connect(e->d_name);
  if (directory) closedir(directory);
  if (!d) printf("HDMI: no desktop answers in %s\n", runtime ? runtime : "(no XDG_RUNTIME_DIR)");
  return d;
}

/* Shared memory cut into `count` buffers. */
static void *make_buffers(int w, int h, int count, struct wl_buffer **made, size_t *size) {
  const size_t each = (size_t)w * h * 4;
  *size = each * count;
  const int fd = memfd_create("smw-hdmi", MFD_CLOEXEC);
  if (fd < 0) return NULL;
  void *map = ftruncate(fd, *size) ? MAP_FAILED : mmap(NULL, *size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map != MAP_FAILED) {
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, *size);
    for (int i = 0; i < count; ++i)
      made[i] = wl_shm_pool_create_buffer(pool, i * each, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
  }
  close(fd);
  return map == MAP_FAILED ? NULL : map;
}
static void buffer_free(void *data, struct wl_buffer *b) { (void)b; ((struct Buffer *)data)->busy = false; }
static const struct wl_buffer_listener buffer_events = {.release = buffer_free};
static bool size_buffers(int w, int h) {
  if (memory && w == buffer_width && h == buffer_height) return true;
  if (memory) {
    for (int i = 0; i < 3; ++i) wl_buffer_destroy(buffers[i].buffer);
    munmap(memory, memory_size);
  }
  struct wl_buffer *made[3];
  memory = make_buffers(w, h, 3, made, &memory_size);
  if (!memory) return false;
  for (int i = 0; i < 3; ++i) {
    buffers[i] = (struct Buffer){made[i], (uint32_t *)memory + (size_t)i * w * h, false};
    wl_buffer_add_listener(made[i], &buffer_events, &buffers[i]);
  }
  buffer_width = w;
  buffer_height = h;
  return true;
}

static void window_size(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
  (void)d; (void)t;
  offered_width = w;
  offered_height = h;
  fullscreen = false;
  uint32_t *state;
  wl_array_for_each(state, states) if (*state == XDG_TOPLEVEL_STATE_FULLSCREEN) fullscreen = true;
}
static void window_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; closed = true; }
static const struct xdg_toplevel_listener window_events = {.configure = window_size, .close = window_close};
static void role_configure(void *d, struct xdg_surface *r, uint32_t serial) {
  (void)d;
  xdg_surface_ack_configure(r, serial);
  /* No size: ours to choose. Half the screen's height, in the wide view's shape. */
  const int w = offered_width > 0 ? offered_width : chosen->height / 2 * 32 / 17;
  const int h = offered_height > 0 ? offered_height : chosen->height / 2;
  resized |= !configured || w != width || h != height;
  width = w;
  height = h;
  configured = true;
}
static const struct xdg_surface_listener role_events = {.configure = role_configure};

static void open_window(bool windowed) {
  surface = wl_compositor_create_surface(compositor);
  picture = wl_compositor_create_surface(compositor);
  place = wl_subcompositor_get_subsurface(subcompositor, picture, surface);
  wl_subsurface_set_desync(place);
  surface_view = wp_viewporter_get_viewport(viewporter, surface);
  picture_view = wp_viewporter_get_viewport(viewporter, picture);
  role = xdg_wm_base_get_xdg_surface(shell, surface);
  xdg_surface_add_listener(role, &role_events, NULL);
  window = xdg_surface_get_toplevel(role);
  xdg_toplevel_add_listener(window, &window_events, NULL);
  xdg_toplevel_set_title(window, "Super Mario World");
  xdg_toplevel_set_app_id(window, "smw-hdmi");
  if (decorations) {
    decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(decorations, window);
    zxdg_toplevel_decoration_v1_set_mode(decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
  }
  if (!windowed) xdg_toplevel_set_fullscreen(window, chosen->output);
  configured = false;
  wl_surface_commit(surface);
}
static void close_window(void) {
  if (!window) return;
  if (frame) wl_callback_destroy(frame);
  frame = NULL;
  if (decoration) zxdg_toplevel_decoration_v1_destroy(decoration);
  decoration = NULL;
  wp_viewport_destroy(picture_view);
  wp_viewport_destroy(surface_view);
  wl_subsurface_destroy(place);
  wl_surface_destroy(picture);
  xdg_toplevel_destroy(window);
  xdg_surface_destroy(role);
  wl_surface_destroy(surface);
  window = NULL;
}

static bool presented;
static void frame_done(void *d, struct wl_callback *c, uint32_t t) {
  (void)d; (void)t;
  wl_callback_destroy(c);
  frame = NULL;
  presented = true;
}
static const struct wl_callback_listener frame_events = {.done = frame_done};

/* Twice the size first, so that the desktop's smooth enlarging keeps edges. */
static void enlarge(uint32_t *to, const uint32_t *from, int w, int h, int times) {
  for (int y = 0; y < h; ++y, from += w) {
    uint32_t *row = to;
    if (times == 1) memcpy(row, from, (size_t)w * 4);
    else for (int x = 0; x < w; ++x) row[2 * x] = row[2 * x + 1] = from[x];
    to += w * times;
    if (times == 2) {
      memcpy(to, row, (size_t)w * 8);
      to += w * times;
    }
  }
}
static void draw(SecondScreenShared *s, struct Buffer *to) {
  static Area last;
  const int w = (int)s->pictures[s->front].width, h = (int)s->pictures[s->front].height;
  const Area area = FitPicture(s, width, height);
  enlarge(to->pixels, SecondScreenPixels(s, s->front), w, h, buffer_width / w);
  to->busy = true;
  const bool moved = resized || memcmp(&last, &area, sizeof(area));
  if (moved) {
    wp_viewport_set_destination(picture_view, area.width, area.height);
    wl_subsurface_set_position(place, area.x, area.y);
  }
  wl_surface_attach(picture, to->buffer, 0, 0);
  wl_surface_damage(picture, 0, 0, INT32_MAX, INT32_MAX);
  frame = wl_surface_frame(picture);
  wl_callback_add_listener(frame, &frame_events, NULL);
  wl_surface_commit(picture);
  if (moved) { /* the position belongs to the window */
    wl_surface_attach(surface, black, 0, 0);
    wl_surface_damage(surface, 0, 0, INT32_MAX, INT32_MAX);
    wp_viewport_set_destination(surface_view, width, height);
    wl_surface_commit(surface);
  }
  last = area;
  resized = false;
}

/* Handles what the desktop sent, waiting a moment for it. */
static bool listen(int milliseconds) {
  while (wl_display_prepare_read(display)) if (wl_display_dispatch_pending(display) < 0) return false;
  if (wl_display_flush(display) < 0 && errno != EAGAIN) { wl_display_cancel_read(display); return false; }
  struct pollfd p = {wl_display_get_fd(display), POLLIN, 0};
  if (poll(&p, 1, milliseconds) > 0) {
    if (wl_display_read_events(display) < 0) return false;
  } else wl_display_cancel_read(display);
  return wl_display_dispatch_pending(display) >= 0;
}

bool RunOnDesktop(SecondScreenShared *s) {
  display = find_desktop();
  if (!display) return false;
  struct wl_registry *registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &registry_events, NULL);
  wl_display_roundtrip(display);
  wl_display_roundtrip(display);
  /* The largest screen: the panel may be one of the desktop's. */
  for (int i = 0; i < output_count; ++i)
    if (!(outputs[i].width == 320 && outputs[i].height == 170) &&
        (!chosen || outputs[i].width * outputs[i].height > chosen->width * chosen->height)) chosen = &outputs[i];
  size_t size;
  if (!compositor || !subcompositor || !shm || !shell || !viewporter || !chosen || chosen->height <= 0 ||
      !make_buffers(1, 1, 1, &black, &size)) {
    printf("HDMI: the desktop %s\n", chosen ? "is too old" : "has no other screen");
    wl_display_disconnect(display);
    return false;
  }
  printf("HDMI: on the desktop, %dx%d\n", chosen->width, chosen->height);
  uint32_t appearing = 0;
  bool windowed = false, waiting = false; /* a picture was taken but not drawn */
  unsigned shown = 0;
  struct timespec since, now;
  while (GameWaits(s) && !closed) {
    FollowSound(s);
    const uint32_t wanted = atomic_load(&s->wanted);
    if (!wanted && window) {
      close_window();
      clock_gettime(CLOCK_MONOTONIC, &now);
      const double seconds = now.tv_sec - since.tv_sec + (now.tv_nsec - since.tv_nsec) / 1e9;
      printf("HDMI: %u pictures, %.1f a second\n", shown, shown / (seconds > 0 ? seconds : 1));
    } else if (wanted && !window) {
      windowed = atomic_load(&s->windowed);
      open_window(windowed);
      presented = false;
      shown = 0;
      clock_gettime(CLOCK_MONOTONIC, &since);
    } else if (window && windowed != (bool)atomic_load(&s->windowed)) {
      windowed = !windowed;
      if (windowed) xdg_toplevel_unset_fullscreen(window);
      else xdg_toplevel_set_fullscreen(window, chosen->output);
    }
    appearing = wanted;
    if (window && configured && !frame) {
      if (presented) { /* the desktop has put one on the screen */
        presented = false;
        ++shown;
        atomic_fetch_add(&s->shown, 1);
        atomic_store(&s->showing, appearing);
      }
      waiting |= TakePicture(s) || resized;
      const int w = (int)s->pictures[s->front].width, h = (int)s->pictures[s->front].height;
      if (waiting && w > 0 && h > 0 && w <= kSecondScreenMaxWidth && h <= kSecondScreenMaxHeight) {
        const int times = w <= kSecondScreenMaxWidth / 2 ? 2 : 1;
        if (!size_buffers(w * times, h * times)) break;
        for (int i = 0; i < 3 && waiting; ++i)
          if (!buffers[i].busy) { draw(s, &buffers[i]); waiting = false; }
      }
    }
    if (!listen(window ? 3 : 20)) {
      printf("HDMI: the desktop closed the connection: %s\n", strerror(errno));
      break;
    }
  }
  close_window();
  wl_display_disconnect(display);
  return true;
}
