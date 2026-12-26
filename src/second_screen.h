#pragma once
/* The same pictures on another screen, for handhelds whose own panel SDL
 * drives alone. A helper program owns that screen, so neither its driver nor a
 * desktop session there can take the game down.
 *
 * The two share this memory. Three picture buffers go round: the game fills
 * `back`, the helper shows `front`, and `middle` holds the newest finished one.
 * Either side trades its own for the middle one in a single step. */
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
  kSecondScreenMaxWidth = 1024, kSecondScreenMaxHeight = 480,
  kSecondScreenFresh = 0x80, /* in `middle`: not shown yet */
  kSecondScreenHeader = 4096,
  kSecondScreenBuffer = kSecondScreenMaxWidth * kSecondScreenMaxHeight * 4,
  kSecondScreenSize = kSecondScreenHeader + 3 * kSecondScreenBuffer,
};
typedef struct SecondScreenShared {
  _Atomic uint32_t middle, stop;
  _Atomic uint32_t wanted;   /* 0: hidden. Else a new number each time it is to appear */
  _Atomic uint32_t showing;  /* the last such number that a picture appeared for */
  _Atomic uint32_t windowed; /* 1: a window on the desktop */
  _Atomic uint32_t sound;    /* 1: the game's sound goes there too */
  _Atomic uint32_t sent, shown; /* count pictures, so that a stuck screen is noticed */
  uint32_t back;  /* the game's */
  uint32_t front; /* the helper's; a later helper goes on with it */
  struct { uint32_t width, height, aspect_width, aspect_height, number; } pictures[3];
} SecondScreenShared;
static inline uint32_t *SecondScreenPixels(SecondScreenShared *s, uint32_t buffer) {
  return (uint32_t *)((uint8_t *)s + kSecondScreenHeader + (size_t)buffer * kSecondScreenBuffer);
}

/* On the game thread; false when the key means nothing here. H goes from the
 * panel to both to HDMI; F puts HDMI in a window on the desktop there, or back
 * to full screen. */
bool SecondScreenKey(int key);
/* Once per frame, on the game thread: goes back to the panel when HDMI fails. */
void SecondScreenPoll(void);
/* From the drawing thread, with each finished picture. False: HDMI has the
 * picture alone, so leave the panel dark. */
bool SecondScreenPicture(const uint8_t *pixels, int width, int height,
                         int aspect_width, int aspect_height);
