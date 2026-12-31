#define _GNU_SOURCE
#include "panel_screen.h"
#include <SDL.h>
#include <drm/drm.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

enum { kConnectorSpi = 19, kMost = 8 }; /* DRM_MODE_CONNECTOR_SPI */
static int card = -1;           /* SDL's: only the first to open it may draw */
static int own = -1;            /* opened here, when SDL came too early to draw */
static bool held;               /* another program had the screen */
static struct drm_mode_modeinfo mode;
static uint32_t crtc;
static int shared = -1;         /* the picture's memory, when the processor may cache it */
static int console = -1;        /* or the text console's picture */
static int width, height, bytes; /* bytes of a pixel */
static size_t stride, size;
static uint32_t handle, fb;
static uint8_t *screen, *picture;
static bool filled;
static struct drm_mode_crtc before, ours;
static uint32_t connector;
static unsigned refused;

static int ask(int fd, unsigned long request, void *data) {
  int result;
  do result = ioctl(fd, request, data); while (result < 0 && (errno == EINTR || errno == EAGAIN));
  return result;
}
static bool say(const char *what) {
  printf("Panel: %s: %s\n", what, strerror(errno));
  return false;
}
/* SDL does not tell which card it opened in all its versions. */
static int find_card(void) {
  for (int fd = 3; fd < 256; ++fd) {
    char link[32], path[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t length = readlink(link, path, sizeof(path) - 1);
    if (length <= 0) continue;
    path[length] = 0;
    if (!strncmp(path, "/dev/dri/card", 13)) return fd;
  }
  return -1;
}
static bool find_panel(void) {
  uint32_t crtcs[kMost], connectors[kMost];
  struct drm_mode_card_res all = {.crtc_id_ptr = (uintptr_t)crtcs, .count_crtcs = kMost,
    .connector_id_ptr = (uintptr_t)connectors, .count_connectors = kMost};
  if (ask(card, DRM_IOCTL_MODE_GETRESOURCES, &all)) return say("no screens");
  if (!all.count_crtcs || all.count_crtcs > kMost || all.count_connectors > kMost) return false;
  for (uint32_t i = 0; i < all.count_connectors; ++i) {
    struct drm_mode_modeinfo modes[kMost];
    struct drm_mode_get_connector c = {.connector_id = connectors[i], .modes_ptr = (uintptr_t)modes, .count_modes = kMost};
    if (ask(card, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connector_type != kConnectorSpi ||
        !c.count_modes || c.count_modes > kMost) continue;
    connector = connectors[i];
    mode = modes[0];
    crtc = crtcs[0]; /* such a panel has one */
    return true;
  }
  return false;
}
static bool send_band(int first, int last) {
  struct drm_clip_rect band = {0, (unsigned short)first, (unsigned short)width, (unsigned short)(last + 1)};
  struct drm_mode_fb_dirty_cmd dirty = {.fb_id = fb, .num_clips = 1, .clips_ptr = (uintptr_t)&band};
  return !ask(card, DRM_IOCTL_MODE_DIRTYFB, &dirty);
}
/* The driver reads the whole picture before it sends it. From the memory a card
 * gives out, which the processor does not cache, that takes 7 ms of the 24 that a
 * picture needs; from this it takes less than one. */
static bool cached_memory(void) {
  static const char *const heaps[] = {"/dev/dma_heap/linux,cma", "/dev/dma_heap/default_cma_region", "/dev/dma_heap/reserved"};
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  stride = (size_t)width * 2;
  size = (stride * height + page - 1) / page * page;
  for (size_t i = 0; i < sizeof(heaps) / sizeof(*heaps); ++i) {
    const int heap = open(heaps[i], O_RDWR | O_CLOEXEC);
    if (heap < 0) continue;
    struct dma_heap_allocation_data got = {.len = size, .fd_flags = O_RDWR | O_CLOEXEC};
    const int failed = ask(heap, DMA_HEAP_IOCTL_ALLOC, &got);
    close(heap);
    if (failed) continue;
    struct drm_prime_handle given = {.fd = (int)got.fd};
    if (!ask(card, DRM_IOCTL_PRIME_FD_TO_HANDLE, &given)) {
      void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, (int)got.fd, 0);
      handle = given.handle;
      shared = (int)got.fd;
      if (map != MAP_FAILED) {
        screen = map;
        return true;
      }
      return false; /* free_buffer clears up */
    }
    close((int)got.fd);
  }
  return false;
}
/* Around writing to it, as the card does not look into the processor's cache. */
static void writing(bool start) {
  struct dma_buf_sync sync = {(start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_WRITE};
  if (shared >= 0) ask(shared, DMA_BUF_IOCTL_SYNC, &sync);
}
static void free_buffer(void) {
  if (ours.fb_id && before.fb_id) {
    /* What was there before, as removing its picture turns the panel off. */
    before.set_connectors_ptr = (uintptr_t)&connector;
    before.count_connectors = 1;
    ask(card, DRM_IOCTL_MODE_SETCRTC, &before);
  }
  ours.fb_id = 0;
  if (screen) munmap(screen, size);
  if (fb) ask(card, DRM_IOCTL_MODE_RMFB, &fb);
  if (handle && shared >= 0) {
    struct drm_gem_close gone = {.handle = handle};
    ask(card, DRM_IOCTL_GEM_CLOSE, &gone);
  } else if (handle) {
    struct drm_mode_destroy_dumb gone = {.handle = handle};
    ask(card, DRM_IOCTL_MODE_DESTROY_DUMB, &gone);
  }
  if (shared >= 0) close(shared);
  shared = -1;
  screen = NULL;
  fb = handle = 0;
}
static bool cards_memory(void) {
  struct drm_mode_create_dumb made = {.width = width, .height = height, .bpp = 16};
  if (ask(card, DRM_IOCTL_MODE_CREATE_DUMB, &made)) return say("no memory for a picture");
  handle = made.handle;
  stride = made.pitch;
  size = made.size;
  struct drm_mode_map_dumb where = {.handle = handle};
  if (ask(card, DRM_IOCTL_MODE_MAP_DUMB, &where)) return say("no picture buffer");
  void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, card, (off_t)where.offset);
  if (map == MAP_FAILED) return say("no picture buffer");
  screen = map;
  return true;
}
static bool open_direct(bool cached) {
  if (!(cached ? cached_memory() : cards_memory())) return false;
  struct drm_mode_fb_cmd add = {.width = width, .height = height, .pitch = (uint32_t)stride, .bpp = 16, .depth = 16, .handle = handle};
  if (ask(card, DRM_IOCTL_MODE_ADDFB, &add)) return say("no picture buffer");
  fb = add.fb_id;
  writing(true);
  memset(screen, 0, size);
  writing(false);
  before = (struct drm_mode_crtc){.crtc_id = crtc};
  if (ask(card, DRM_IOCTL_MODE_GETCRTC, &before)) before.fb_id = 0;
  ours = (struct drm_mode_crtc){.crtc_id = crtc, .fb_id = fb, .set_connectors_ptr = (uintptr_t)&connector,
    .count_connectors = 1, .mode = mode, .mode_valid = 1};
  if (ask(card, DRM_IOCTL_MODE_SETCRTC, &ours)) {
    held = errno == EACCES || errno == EPERM;
    ours.fb_id = 0; /* nothing to put back */
    return say("another program has the screen");
  }
  if (!send_band(0, height - 1)) return say("the screen refused a picture");
  bytes = 2;
  return true;
}
/* The console's picture has its memory since the system started. */
static bool open_console(void) {
  for (int i = 0; i < kMost; ++i) {
    char path[16];
    snprintf(path, sizeof(path), "/dev/fb%d", i);
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) continue;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (!ask(fd, FBIOGET_VSCREENINFO, &v) && !ask(fd, FBIOGET_FSCREENINFO, &f) && (int)v.xres == width &&
        (int)v.yres == height && !v.yoffset && (v.bits_per_pixel == 16 || v.bits_per_pixel == 32)) {
      console = fd;
      bytes = v.bits_per_pixel / 8;
      stride = f.line_length;
      ask(card, DRM_IOCTL_DROP_MASTER, NULL); /* it is not shown while a program owns the screen */
      return true;
    }
    close(fd);
  }
  printf("Panel: no console picture of its size either\n");
  return false;
}

static bool open_either(void) {
  held = false;
  if (!getenv("SMW_PANEL_UNCACHED") && open_direct(true)) return true;
  free_buffer();
  if (!held && open_direct(false)) return true;
  free_buffer();
  return false;
}
/* Shortly after the system started, its start-up picture may still have the
 * screen, and hides the console's. Only a card opened after it is gone may draw. */
static void take_over(void) {
  char link[32], path[64];
  snprintf(link, sizeof(link), "/proc/self/fd/%d", card);
  const ssize_t length = readlink(link, path, sizeof(path) - 1);
  if (length <= 0) return;
  path[length] = 0;
  const int fd = open(path, O_RDWR | O_CLOEXEC), old = card, old_bytes = bytes;
  const size_t old_stride = stride;
  if (fd < 0) return;
  if (ask(fd, DRM_IOCTL_SET_MASTER, NULL)) {
    close(fd);
    return;
  }
  uint8_t *larger = calloc((size_t)width * height, 2);
  card = fd;
  if (!larger || !open_either()) {
    free(larger);
    card = old;
    bytes = old_bytes;
    stride = old_stride;
    close(fd);
    held = false; /* not worth another try */
    return;
  }
  free(picture);
  picture = larger;
  own = fd;
  close(console);
  console = -1;
  filled = false;
  printf("Panel: the screen is free now, %s\n", shared >= 0 ? "directly, cached" : "directly");
}

bool PanelScreenOpen(int *w, int *h) {
  const char *driver = SDL_GetCurrentVideoDriver();
  if (!driver || SDL_strcasecmp(driver, "KMSDRM") || getenv("SMW_PANEL_SDL")) return false;
  if ((card = find_card()) < 0 || !find_panel()) return false;
  width = mode.hdisplay;
  height = mode.vdisplay;
  ask(card, DRM_IOCTL_SET_MASTER, NULL); /* it usually is already */
  bool open = open_either() || open_console();
  if (open && !(picture = calloc((size_t)width * height, bytes))) open = false;
  if (!open) {
    PanelScreenClose();
    ask(card, DRM_IOCTL_SET_MASTER, NULL);
    return false;
  }
  printf("Panel: %s, %dx%d\n", shared >= 0 ? "directly, cached" : console < 0 ? "directly" : "through the console", width, height);
  *w = width;
  *h = height;
  return true;
}
bool PanelScreenShow(const uint32_t *pixels, int w, int h) {
  if (w != width || h != height) return false;
  static unsigned waited;
  if (console >= 0 && held && ++waited % 16 == 0) take_over();
  /* Only the rows that changed: the panel's connection is slow. */
  const size_t row = (size_t)width * bytes;
  int first = -1, last = -1;
  uint32_t line[4096];
  static unsigned count;
  if (screen && ++count % 64 == 0) {
    struct drm_mode_crtc now = {.crtc_id = ours.crtc_id};
    if (!ask(card, DRM_IOCTL_MODE_GETCRTC, &now) && now.fb_id != fb) {
      ask(card, DRM_IOCTL_SET_MASTER, NULL); /* something else was shown meanwhile */
      ask(card, DRM_IOCTL_MODE_SETCRTC, &ours);
      filled = false;
    }
  }
  if (row > sizeof(line)) return false;
  for (int y = 0; y < height; ++y, pixels += width) {
    if (bytes == 2) {
      uint16_t *out = (uint16_t *)line;
      for (int x = 0; x < width; ++x)
        out[x] = (uint16_t)((pixels[x] >> 8 & 0xf800) | (pixels[x] >> 5 & 0x07e0) | (pixels[x] >> 3 & 0x001f));
    } else memcpy(line, pixels, row);
    uint8_t *kept = picture + y * row;
    if (filled && !memcmp(kept, line, row)) continue;
    memcpy(kept, line, row);
    if (first < 0) {
      first = y;
      if (screen) writing(true);
    }
    if (screen) memcpy(screen + y * stride, line, row);
    last = y;
  }
  filled = true;
  if (first < 0) return true;
  if (screen) writing(false);
  bool sent = true;
  if (screen) sent = send_band(first, last);
  else {
    for (int y = first; y <= last && sent; ++y)
      sent = pwrite(console, picture + y * row, row, (off_t)(y * stride)) == (ssize_t)row;
    usleep(16000); /* the system sends it later, on its own */
  }
  if (sent) return true;
  if (!refused++) say("the screen refused a picture");
  filled = false;
  usleep(16000);
  return false;
}
void PanelScreenClose(void) {
  free_buffer();
  if (console >= 0) close(console);
  if (own >= 0) close(own);
  own = -1;
  held = false;
  free(picture);
  console = -1;
  picture = NULL;
  filled = false;
  if (refused) printf("Panel: %u pictures refused\n", refused);
  refused = 0;
}
