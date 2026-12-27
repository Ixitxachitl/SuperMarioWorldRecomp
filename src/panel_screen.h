/* The CardputerZero's own panel without OpenGL in between. SDL draws there
 * through a software OpenGL, which takes most of a processor core and new
 * graphics memory for its pictures; when the system has none left, the panel
 * stays as it was. Here one small buffer stays on the panel. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
/* All on the display thread. False: this is not that panel, use SDL. */
bool PanelScreenOpen(int *width, int *height);
/* Returns once the panel has the picture. */
bool PanelScreenShow(const uint32_t *pixels, int width, int height);
void PanelScreenClose(void);
