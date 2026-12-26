/* ROM-free speed test of the emulated SNES hardware on the CardputerZero.
 *
 * Times the three per-frame costs that exist whatever the game logic does:
 * drawing the picture, running the sound CPU and mixer, and scaling the
 * picture to the 320x170 panel. All graphics and sound data are synthetic.
 *
 * It does NOT measure the recompiled game code, the title's own renderer
 * (src/smw_renderer.c), SDL, or how fast the panel accepts frames.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "snes/snes.h"
#include "snes/ppu.h"
#include "snes/apu.h"
#include "snes/dsp.h"
#include "snes/spc.h"

/* Link seams the full runner normally provides. */
Snes *g_snes;
int snes_frame_counter;
unsigned char g_snesrecomp_last_hdmaen;
uint64_t g_apu_timer0_total_ticks;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
uint16_t WsShadowTile(int layer, int x, uint32_t y, uint16_t h, uint16_t map,
                      uint16_t real_tile) {
  (void)layer; (void)x; (void)y; (void)h; (void)map;
  return real_tile;
}
bool WsShadowLayerActive(int layer) { (void)layer; return false; }
bool WsShadowWorldPixel(int layer, int x, uint32_t y, uint16_t scroll,
                        int32_t *wx, int32_t *wy) {
  (void)layer; (void)x; (void)y; (void)scroll; (void)wx; (void)wy;
  return false;
}
uint32_t WsShadowWorldX(int layer) { (void)layer; return 0; }
uint32_t WsShadowWorldY(int layer) { (void)layer; return 0; }
uint32_t WsShadowPresentWorldY(int layer, int x) { (void)layer; (void)x; return 0; }
uint32_t WsShadowScrollX(int layer) { (void)layer; return 0; }
uint32_t WsShadowScrollY(int layer) { (void)layer; return 0; }
void WsShadowOnVramWrite(uint16_t adr, uint16_t value) { (void)adr; (void)value; }

enum { kLines = 224, kPanelW = 320, kPanelH = 170,
       /* 1.024 MHz sound CPU at 60 pictures per second. */
       kApuCyclesPerFrame = 17067 };
#define FRAME_BUDGET_MS (1000.0 / 60.0988)

static uint32_t g_pixels[kPpuBufWidth * 240];
static uint16_t g_panel[kPanelW * kPanelH];

static uint32_t g_rng = 0x1000f00du;
static uint32_t rnd(void) {
  g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
  return g_rng;
}

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static uint64_t hash_bytes(uint64_t h, const void *data, size_t len) {
  const uint8_t *p = data;
  for (size_t i = 0; i < len; i++) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}

/* A mode 1 scene shaped like a busy level: two 16-colour layers, a status
 * bar layer, colour math and 96 sprites. */
static void scene_init(Ppu *ppu, int extra) {
  ppu_reset(ppu);
  for (int i = 0; i < 256; i++) ppu->cgram[i] = (uint16_t)(rnd() & 0x7fff);
  for (size_t i = 0; i < sizeof(ppu->vram) / sizeof(ppu->vram[0]); i++)
    ppu->vram[i] = (uint16_t)rnd();
  for (int i = 0; i < 128; i++) {
    unsigned y = i < 96 ? 16 + rnd() % 190 : 240;
    ppu->oam[i * 2] = (uint16_t)((y << 8) | (rnd() & 0xff));
    ppu->oam[i * 2 + 1] = (uint16_t)(rnd() & 0x3fff);
  }
  memset(ppu->highOam, 0, sizeof(ppu->highOam));
  ppu->inidisp = 0x0f;
  ppu->bgmode = 1;
  ppu->screenEnabled[0] = 0x15;
  ppu->screenEnabled[1] = 0x02;
  ppu->bgXsc[0] = 0x04;
  ppu->bgXsc[1] = 0x08;
  ppu->bgXsc[2] = 0x0c;
  ppu->bgTileAdr = 0x3210;
  ppu->cgwsel = 0x02;
  ppu->cgadsub = 0x20;
  /* Not ...Centered: that one only pads the sides with black. */
  PpuSetExtraSpace(ppu, (uint16_t)extra);
}

static void draw_frame(Ppu *ppu, int frame) {
  ppu->hScroll[0] = (uint16_t)frame;
  ppu->hScroll[1] = (uint16_t)(frame / 2);
  PpuBeginDrawing(ppu, (uint8_t *)g_pixels, kPpuBufWidth * sizeof(uint32_t),
                  kPpuRenderFlags_NewRenderer | kPpuRenderFlags_NoSpriteLimits);
  for (int line = 0; line <= kLines; line++) ppu_runLine(ppu, line);
}

/* Nearest-neighbour scale to RGB565, the panel's format. */
static void scale_to_panel(int src_w) {
  int out_w = src_w * kPanelH / kLines;
  if (out_w > kPanelW) out_w = kPanelW;
  int left = (kPanelW - out_w) / 2;
  for (int y = 0; y < kPanelH; y++) {
    const uint32_t *src = g_pixels + (y * kLines / kPanelH) * kPpuBufWidth;
    uint16_t *dst = g_panel + y * kPanelW + left;
    uint32_t step = ((uint32_t)src_w << 16) / (uint32_t)out_w, pos = 0;
    for (int x = 0; x < out_w; x++, pos += step) {
      uint32_t c = src[pos >> 16];
      dst[x] = (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
    }
  }
}

/* Eight looping voices with echo, plus a small program polling the timers. */
static Apu *sound_init(void) {
  static const uint8_t code[] = {0xe4, 0xfd, 0xc4, 0xf4, 0xbc, 0x2f, 0xf9};
  Apu *apu = apu_init();
  if (!apu) return NULL;
  apu_reset(apu);
  memcpy(apu->ram + 0x200, code, sizeof(code));
  apu->romReadable = false;
  apu->spc->pc = 0x200;
  apu->cpuCyclesLeft = 0;
  for (int i = 0; i < 8; i++) {          /* directory $1000, samples $2000 */
    uint16_t at = (uint16_t)(0x2000 + i * 0x100);
    uint8_t *dir = apu->ram + 0x1000 + i * 4;
    dir[0] = dir[2] = (uint8_t)at;
    dir[1] = dir[3] = (uint8_t)(at >> 8);
    for (int b = 0; b < 16; b++) {
      uint8_t *brr = apu->ram + at + b * 9;
      brr[0] = b == 15 ? 0x93 : 0x90;    /* last block: loop + end */
      for (int n = 1; n < 9; n++) brr[n] = (uint8_t)rnd();
    }
  }
  for (int v = 0; v < 8; v++) {
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 0), 0x40);
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 1), 0x40);
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 2), (uint8_t)(v * 31));
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 3), (uint8_t)(8 + v));
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 4), (uint8_t)v);
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 5), 0x8f);
    dsp_write(apu->dsp, (uint8_t)(v * 16 + 6), 0xe0);
  }
  dsp_write(apu->dsp, 0x5d, 0x10);  /* sample directory */
  dsp_write(apu->dsp, 0x0c, 0x60);
  dsp_write(apu->dsp, 0x1c, 0x60);
  dsp_write(apu->dsp, 0x2c, 0x20);
  dsp_write(apu->dsp, 0x3c, 0x20);
  dsp_write(apu->dsp, 0x4d, 0xff);  /* echo on every voice */
  dsp_write(apu->dsp, 0x6d, 0x80);
  dsp_write(apu->dsp, 0x7d, 0x03);
  dsp_write(apu->dsp, 0x0f, 0x7f);
  dsp_write(apu->dsp, 0x6c, 0x00);  /* unmute, echo writes on */
  dsp_write(apu->dsp, 0x4c, 0xff);  /* key on */
  return apu;
}

static int by_value(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

static double report(const char *name, double *ms, int n) {
  double sum = 0;
  for (int i = 0; i < n; i++) sum += ms[i];
  qsort(ms, (size_t)n, sizeof(*ms), by_value);
  double p99 = ms[(int)((n - 1) * 0.99)];
  printf("%-26s avg %7.3f ms   99%% %7.3f ms   %5.1f%% of a 60 fps frame\n",
         name, sum / n, p99, 100.0 * sum / n / FRAME_BUDGET_MS);
  return sum / n;
}

/* The last widescreen picture, to see that the timed scene is a full one. */
static int write_ppm(const char *path, int width) {
  FILE *f = fopen(path, "wb");
  if (!f) { perror(path); return 1; }
  fprintf(f, "P6\n%d %d\n255\n", width, kLines);
  for (int y = 0; y < kLines; y++)
    for (int x = 0; x < width; x++) {
      uint32_t c = g_pixels[y * kPpuBufWidth + x];
      uint8_t rgb[3] = {(uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
      fwrite(rgb, 1, 3, f);
    }
  return fclose(f) != 0;
}

int main(int argc, char **argv) {
  int frames = argc > 1 ? atoi(argv[1]) : 600;
  if (frames < 1 || frames > 100000) {
    fprintf(stderr, "usage: %s [frames 1-100000] [picture.ppm]\n", argv[0]);
    return 2;
  }
  double *ms = malloc(sizeof(double) * (size_t)frames);
  Ppu *ppu = ppu_init();
  Apu *apu = sound_init();
  if (!ms || !ppu || !apu) return 1;
  uint64_t hash = 1469598103934665603ull;

  /* 82 extra columns a side is 420x224: the panel's 320:170 shape. */
  static const struct { const char *name; int extra; } views[] = {
    {"picture, 4:3", 0}, {"picture, widescreen", 82}};
  double picture = 0, scale = 0;
  for (int v = 0; v < 2; v++) {
    g_rng = 0x1000f00du;
    scene_init(ppu, views[v].extra);
    for (int f = 0; f < frames; f++) {
      double t = now_ms();
      draw_frame(ppu, f);
      ms[f] = now_ms() - t;
    }
    picture = report(views[v].name, ms, frames);
    hash = hash_bytes(hash, g_pixels, sizeof(uint32_t) * kPpuBufWidth * kLines);
  }
  if (argc > 2 && write_ppm(argv[2], 256 + 2 * 82)) return 1;
  for (int f = 0; f < frames; f++) {
    double t = now_ms();
    scale_to_panel(256 + 2 * 82);
    ms[f] = now_ms() - t;
  }
  scale = report("scale to 320x170", ms, frames);
  hash = hash_bytes(hash, g_panel, sizeof(g_panel));

  unsigned loud = 0;
  for (int f = 0; f < frames; f++) {
    double t = now_ms();
    apu_runCycles(apu, kApuCyclesPerFrame);
    ms[f] = now_ms() - t;
    int16_t l, r;
    dsp_peek(apu->dsp, 0, &l, &r);
    loud += l != 0 || r != 0;
    dsp_advance(apu->dsp, kApuCyclesPerFrame / 32);
  }
  double sound = report("sound, 8 voices + echo", ms, frames);
  hash = hash_bytes(hash, apu->ram, sizeof(apu->ram));

  double total = picture + scale + sound;
  printf("\nwidescreen + scale + sound: %.3f ms of %.3f ms, on one core\n",
         total, FRAME_BUDGET_MS);
  printf("left for game code and display: %.3f ms\n", FRAME_BUDGET_MS - total);
  printf("check: frames=%d audible=%u hash=%016llx\n", frames, loud,
         (unsigned long long)hash);
  apu_free(apu);
  ppu_free(ppu);
  free(ms);
  if (!loud) {
    fprintf(stderr, "sound test produced silence; its timing is not valid\n");
    return 1;
  }
  return 0;
}
