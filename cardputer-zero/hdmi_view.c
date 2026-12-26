/* smw-hdmi: shows the game's pictures on another screen. The game starts it and
 * passes the shared memory of src/second_screen.h as a file descriptor. */
#define _GNU_SOURCE
#include "second_screen.h"
#include <SDL.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *picture, *enlarged;
static int picture_width, picture_height;
static int window_width, window_height;
enum { kEnlarge = 2 };
/* A desktop enlarges a smaller full-screen picture itself, often in the display
 * hardware. Drawing all of 1920x1080 here is too much for a CardputerZero. */
static Uint32 fullscreen = SDL_WINDOW_FULLSCREEN_DESKTOP;
static void choose_fullscreen(int display, const char *driver) {
  const SDL_DisplayMode wanted = {.w = 1280, .h = 720};
  SDL_DisplayMode mode, desktop;
  if (strcmp(driver, "wayland") || SDL_GetDesktopDisplayMode(display, &desktop) || desktop.h <= 720 ||
      desktop.w * 9 != desktop.h * 16 || !SDL_GetClosestDisplayMode(display, &wanted, &mode) ||
      mode.w != 1280 || mode.h != 720 || SDL_SetWindowDisplayMode(window, &mode)) return;
  fullscreen = SDL_WINDOW_FULLSCREEN;
}

/* SDL reports a picture that did not reach the screen only in its log. */
static bool failed;
static void SDLCALL on_log(void *unused, int category, SDL_LogPriority priority, const char *message) {
  static int lines;
  (void)unused;
  if (category == SDL_LOG_CATEGORY_VIDEO && priority >= SDL_LOG_PRIORITY_ERROR) failed = true;
  if (lines < 20) { ++lines; printf("HDMI: %s\n", message); }
}
static bool answers(const char *directory, const char *name) {
  struct sockaddr_un address = {.sun_family = AF_UNIX};
  if (snprintf(address.sun_path, sizeof(address.sun_path), "%s/%s", directory, name) >=
      (int)sizeof(address.sun_path)) return false;
  const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s < 0) return false;
  const bool yes = !connect(s, (struct sockaddr *)&address, sizeof(address));
  if (!yes) printf("HDMI: %s: %s\n", name, strerror(errno));
  close(s);
  return yes;
}
/* A service or an SSH login is not told about the desktop. Its socket is there
 * all the same, perhaps next to one left by a desktop that has ended. */
static void find_desktop(void) {
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (getenv("WAYLAND_DISPLAY")) return;
  DIR *d = runtime ? opendir(runtime) : NULL;
  bool found = false;
  if (d) {
    struct dirent *e;
    while (!found && (e = readdir(d)))
      if (!strncmp(e->d_name, "wayland-", 8) && !strstr(e->d_name, ".lock") && answers(runtime, e->d_name)) {
        setenv("WAYLAND_DISPLAY", e->d_name, 1);
        found = true;
      }
    closedir(d);
  }
  if (!found) printf("HDMI: no desktop answers in %s\n", runtime ? runtime : "(no XDG_RUNTIME_DIR)");
}
static bool open_with(const char *driver, bool windowed) {
  if (SDL_VideoInit(driver)) {
    printf("HDMI: %s: %s\n", driver, SDL_GetError());
    return false;
  }
  /* The largest screen: the panel may be one of the desktop's. */
  int chosen = -1, most = 0;
  SDL_Rect area = {0, 0, 0, 0};
  for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
    SDL_Rect r;
    if (!SDL_GetDisplayBounds(i, &r) && r.w * r.h > most) { chosen = i; most = r.w * r.h; area = r; }
  }
  /* Half the screen's height, in the wide view's shape. */
  window_height = area.h / 2;
  window_width = window_height * 32 / 17;
  if (chosen >= 0 && !(area.w == 320 && area.h == 170))
    window = SDL_CreateWindow("Super Mario World", SDL_WINDOWPOS_CENTERED_DISPLAY(chosen),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(chosen), window_width, window_height,
                              SDL_WINDOW_RESIZABLE);
  if (window) {
    choose_fullscreen(chosen, driver);
    if (!windowed) SDL_SetWindowFullscreen(window, fullscreen);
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
  int width = 0, height = 0;
  SDL_GetRendererOutputSize(renderer, &width, &height);
  printf("HDMI: %s, %s, %dx%d on %dx%d\n", driver, info.name, width, height, area.w, area.h);
  SDL_ShowCursor(windowed ? SDL_ENABLE : SDL_DISABLE);
  SDL_DisableScreenSaver();
  return true;
}
static bool take_picture(SecondScreenShared *s) {
  if (!(atomic_load(&s->middle) & kSecondScreenFresh)) return false;
  s->front = atomic_exchange(&s->middle, s->front) & 3;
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
  const double aspect_width = s->pictures[s->front].aspect_width;
  const double aspect_height = s->pictures[s->front].aspect_height;
  const double shape = aspect_width > 0 && aspect_height > 0 ? aspect_width / aspect_height : 4.0 / 3;
  SDL_Rect to = {0, 0, width, height};
  if (width > height * shape) to.w = (int)(height * shape + 0.5);
  else to.h = (int)(width / shape + 0.5);
  to.x = (width - to.w) / 2;
  to.y = (height - to.h) / 2;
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
int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (argc != 2) return fprintf(stderr, "The game starts this program itself: press H there.\n"), 2;
  const pid_t game = getppid();
  prctl(PR_SET_PDEATHSIG, SIGTERM);
  SecondScreenShared *s = mmap(NULL, kSecondScreenSize, PROT_READ | PROT_WRITE, MAP_SHARED, atoi(argv[1]), 0);
  if (s == MAP_FAILED) return perror("HDMI"), 1;
  if (s->front > 2) return 1;
  SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1"); /* SIGTERM ends it at once */
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2"); /* the device's own; others if it is missing */
  SDL_LogSetOutputFunction(on_log, NULL);
  find_desktop();
  bool windowed = atomic_load(&s->windowed);
  if (!(getenv("WAYLAND_DISPLAY") && open_with("wayland", windowed)) &&
      !(getenv("DISPLAY") && open_with("x11", windowed)) && !open_with("KMSDRM", false)) return 1;
  setpriority(PRIO_PROCESS, 0, 5); /* the game and its sound come first */
  bool shown = false;
  unsigned pictures = 0, busy = 0;
  Uint32 since = SDL_GetTicks();
  int code = 0;
  while (!atomic_load(&s->stop) && getppid() == game) {
    SDL_Event event;
    bool redraw = false, quit = false;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_QUIT) quit = true;
      if (event.type == SDL_WINDOWEVENT) redraw = true;
    }
    if (quit) break;
    if (windowed != (bool)atomic_load(&s->windowed)) {
      windowed = !windowed;
      SDL_SetWindowFullscreen(window, windowed ? 0 : fullscreen);
      if (windowed) SDL_SetWindowSize(window, window_width, window_height);
      SDL_ShowCursor(windowed ? SDL_ENABLE : SDL_DISABLE);
      redraw = true;
    }
    if (take_picture(s) || (redraw && shown)) {
      const Uint32 before = SDL_GetTicks();
      failed = false;
      show(s);
      busy += SDL_GetTicks() - before;
      ++pictures;
      if (failed) {
        /* Something else, such as a desktop, holds this screen. */
        if (!shown) { code = 1; break; }
        SDL_Delay(10);
        continue; /* not counted, so the game goes back to its panel */
      }
      atomic_fetch_add(&s->shown, 1);
      if (!shown) { shown = true; atomic_store(&s->state, kSecondScreen_Showing); }
    } else SDL_Delay(2);
  }
  since = SDL_GetTicks() - since;
  if (pictures && since)
    printf("HDMI: %u pictures, %.1f a second, %.1f ms each\n", pictures, pictures * 1000.0 / since,
           (double)busy / pictures);
  SDL_Quit();
  return code;
}
