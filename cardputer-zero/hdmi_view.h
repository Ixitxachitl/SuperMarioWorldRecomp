#pragma once
/* The two ways smw-hdmi can reach the screen. */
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

/* A window on the desktop. False: there is no desktop to open one on. Else it
 * returns when the game stops it or the player closes the window. */
bool RunOnDesktop(SecondScreenShared *s);
