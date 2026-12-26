#pragma once
/* The ways smw-hdmi can reach the screen. */
#include "second_screen.h"
#include <stdio.h>

/* Takes the newest picture. False: there is no new one. */
bool TakePicture(SecondScreenShared *s);
/* Where a picture of this shape goes in a width x height area. */
typedef struct Area { int x, y, width, height; } Area;
Area FitPicture(const SecondScreenShared *s, int width, int height);
/* Keeps the sound where the game wants it. Call it now and then. */
void FollowSound(SecondScreenShared *s);
/* The game still wants the helper. */
bool GameWaits(SecondScreenShared *s);

/* Copies the newest picture, each pixel `times` (1 or 2) wide and high, so that
 * smooth enlarging afterwards keeps edges. */
void EnlargePicture(const SecondScreenShared *s, void *to, size_t stride, int times);
/* A file next to this program. */
bool OwnFile(const char *name, char *path, size_t size);

/* The whole screen, without the desktop, which is paused meanwhile if there is
 * one. It returns when the game wants something else. False: it cannot be done. */
bool RunDirect(SecondScreenShared *s, bool desktop);
/* A window on the desktop. False: there is no desktop to open one on. Else it
 * returns when the game stops it or the player closes the window. */
bool RunOnDesktop(SecondScreenShared *s);
