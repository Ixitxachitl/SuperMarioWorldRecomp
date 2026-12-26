/* smw-hdmi: shows the game's pictures on another screen. The game starts it and
 * passes the shared memory of src/second_screen.h as a file descriptor. On a
 * desktop hdmi_wayland.c opens a window; without one, SDL here takes the screen. */
#define _GNU_SOURCE
#include "hdmi_view.h"
#include <SDL.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static pid_t game;
static volatile sig_atomic_t told_to_end;
static void end(int unused) { (void)unused; told_to_end = 1; }
bool GameWaits(SecondScreenShared *s) { return !told_to_end && !atomic_load(&s->stop) && getppid() == game; }
bool TakePicture(SecondScreenShared *s) {
  if (!(atomic_load(&s->middle) & kSecondScreenFresh)) return false;
  s->front = atomic_exchange(&s->middle, s->front) & 3;
  return true;
}
Area FitPicture(const SecondScreenShared *s, int width, int height) {
  const double across = s->pictures[s->front].aspect_width, down = s->pictures[s->front].aspect_height;
  const double shape = across > 0 && down > 0 ? across / down : 4.0 / 3;
  Area to = {0, 0, width, height};
  if (width > height * shape) to.width = (int)(height * shape + 0.5);
  else to.height = (int)(width / shape + 0.5);
  if (to.width < 1) to.width = 1;
  if (to.height < 1) to.height = 1;
  to.x = (width - to.width) / 2;
  to.y = (height - to.height) / 2;
  return to;
}
void EnlargePicture(const SecondScreenShared *s, void *to, size_t stride, int times) {
  const int w = (int)s->pictures[s->front].width, h = (int)s->pictures[s->front].height;
  const uint32_t *from = SecondScreenPixels((SecondScreenShared *)s, s->front);
  uint32_t line[kSecondScreenMaxWidth * 2]; /* reading back from a screen buffer is slow */
  uint8_t *row = to;
  for (int y = 0; y < h; ++y, from += w) {
    const uint32_t *whole = from;
    if (times == 2) {
      for (int x = 0; x < w; ++x) line[2 * x] = line[2 * x + 1] = from[x];
      whole = line;
    }
    for (int i = 0; i < times; ++i, row += stride) memcpy(row, whole, (size_t)w * times * 4);
  }
}
bool OwnFile(const char *name, char *path, size_t size) {
  const ssize_t length = readlink("/proc/self/exe", path, size - 1);
  if (length <= 0) return false;
  path[length] = 0;
  char *slash = strrchr(path, '/');
  if (!slash || (size_t)(slash - path) + strlen(name) + 2 > size) return false;
  strcpy(slash + 1, name);
  return true;
}
static pid_t sound_script;
static bool sound_here;
static void start_sound_script(bool here) {
  char program[512], number[16];
  sound_here = here;
  if (!OwnFile("hdmi-sound.sh", program, sizeof(program))) return;
  snprintf(number, sizeof(number), "%d", (int)game);
  fflush(stdout);
  sound_script = fork();
  if (!sound_script) {
    execl("/bin/sh", "sh", program, here ? "on" : "off", number, (char *)NULL);
    _exit(127);
  }
}
void FollowSound(SecondScreenShared *s) {
  /* One at a time, so that on and off cannot overtake each other. */
  if (sound_script > 0 && waitpid(sound_script, NULL, WNOHANG) == 0) return;
  sound_script = 0;
  const bool here = atomic_load(&s->sound);
  if (here != sound_here) start_sound_script(here);
}

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *picture, *enlarged;
static int picture_width, picture_height;
enum { kEnlarge = 2 };

/* SDL reports a picture that did not reach the screen only in its log. */
static bool failed;
static void SDLCALL on_log(void *unused, int category, SDL_LogPriority priority, const char *message) {
  static int lines;
  (void)unused;
  if (category == SDL_LOG_CATEGORY_VIDEO && priority >= SDL_LOG_PRIORITY_ERROR) failed = true;
  if (lines < 20) { ++lines; printf("HDMI: %s\n", message); }
}
static bool open_with(const char *driver) {
  if (SDL_VideoInit(driver)) {
    printf("HDMI: %s: %s\n", driver, SDL_GetError());
    return false;
  }
  int chosen = -1, most = 0;
  SDL_Rect area = {0, 0, 0, 0};
  for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
    SDL_Rect r;
    if (!SDL_GetDisplayBounds(i, &r) && r.w * r.h > most) { chosen = i; most = r.w * r.h; area = r; }
  }
  if (chosen >= 0 && !(area.w == 320 && area.h == 170))
    window = SDL_CreateWindow("Super Mario World", SDL_WINDOWPOS_CENTERED_DISPLAY(chosen),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(chosen), area.w, area.h,
                              SDL_WINDOW_FULLSCREEN_DESKTOP);
  if (window) {
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  }
  if (!renderer) {
    printf("HDMI: %s: %s\n", driver, chosen < 0 ? "no screen" : window ? SDL_GetError() : "no usable screen");
    if (window) SDL_DestroyWindow(window);
    window = NULL;
    SDL_VideoQuit();
    return false;
  }
  SDL_RendererInfo info;
  SDL_GetRendererInfo(renderer, &info);
  printf("HDMI: %s, %s, %dx%d\n", driver, info.name, area.w, area.h);
  SDL_ShowCursor(SDL_DISABLE);
  SDL_DisableScreenSaver();
  return true;
}
static bool take_picture(SecondScreenShared *s) {
  if (!TakePicture(s)) return false;
  const int width = (int)s->pictures[s->front].width, height = (int)s->pictures[s->front].height;
  if (width <= 0 || height <= 0 || width > kSecondScreenMaxWidth || height > kSecondScreenMaxHeight)
    return false;
  if (!picture || picture_width != width || picture_height != height) {
    if (picture) SDL_DestroyTexture(picture);
    if (enlarged) SDL_DestroyTexture(enlarged);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    picture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
    SDL_RendererInfo info;
    /* Whole pixels first, then the odd rest smoothly: sharp but even. */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    enlarged = !SDL_GetRendererInfo(renderer, &info) && (info.flags & SDL_RENDERER_ACCELERATED) &&
        (info.flags & SDL_RENDERER_TARGETTEXTURE)
        ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET,
                            width * kEnlarge, height * kEnlarge) : NULL;
    if (!picture) return false;
    SDL_SetTextureBlendMode(picture, SDL_BLENDMODE_NONE);
    if (enlarged) SDL_SetTextureBlendMode(enlarged, SDL_BLENDMODE_NONE);
    picture_width = width;
    picture_height = height;
  }
  SDL_UpdateTexture(picture, NULL, SecondScreenPixels(s, s->front), width * 4);
  return true;
}
static void show(const SecondScreenShared *s) {
  int width, height;
  if (!picture || SDL_GetRendererOutputSize(renderer, &width, &height)) return;
  const Area area = FitPicture(s, width, height);
  const SDL_Rect to = {area.x, area.y, area.width, area.height};
  SDL_Texture *from = picture;
  if (enlarged && !SDL_SetRenderTarget(renderer, enlarged)) {
    SDL_RenderCopy(renderer, picture, NULL, NULL);
    SDL_SetRenderTarget(renderer, NULL);
    from = enlarged;
  }
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
  SDL_RenderClear(renderer);
  SDL_RenderCopy(renderer, from, NULL, &to);
  SDL_RenderPresent(renderer);
}
/* 1: this screen cannot be used. */
static int run_alone(SecondScreenShared *s) {
  if (RunDirect(s, false)) return 0;
  SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2"); /* the device's own; others if it is missing */
  SDL_LogSetOutputFunction(on_log, NULL);
  if (!(getenv("DISPLAY") && open_with("x11")) && !open_with("KMSDRM")) return 1;
  bool shown = false, quit = false;
  uint32_t wanted;
  /* Hidden means gone here: nothing else could use the screen meanwhile. */
  while (!quit && GameWaits(s) && (wanted = atomic_load(&s->wanted))) {
    FollowSound(s);
    SDL_Event event;
    bool redraw = false;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_QUIT) quit = true;
      if (event.type == SDL_WINDOWEVENT) redraw = true;
    }
    if (!take_picture(s) && !(redraw && shown)) {
      SDL_Delay(2);
      continue;
    }
    failed = false;
    show(s);
    if (failed) {
      /* Something else, such as a desktop, holds this screen. */
      if (!shown) return 1;
      SDL_Delay(10);
      continue; /* not counted, so the game goes back to its panel */
    }
    shown = true;
    atomic_fetch_add(&s->shown, 1);
    atomic_store(&s->showing, wanted);
  }
  SDL_Quit();
  return 0;
}
int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (argc != 2) return fprintf(stderr, "The game starts this program itself: press H there.\n"), 2;
  game = getppid();
  /* Never end at once: the desktop may have to come back first. */
  signal(SIGTERM, end);
  signal(SIGINT, end);
  signal(SIGHUP, end);
  prctl(PR_SET_PDEATHSIG, SIGTERM);
  SecondScreenShared *s = mmap(NULL, kSecondScreenSize, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[1]), 0);
  if (s == MAP_FAILED) return perror("HDMI"), 1;
  if (s->front > 2) return 1;
  const int code = RunOnDesktop(s) ? 0 : run_alone(s);
  if (sound_script > 0) waitpid(sound_script, NULL, 0);
  if (sound_here) start_sound_script(false); /* it goes on by itself */
  return code;
}
