#pragma once

#include <stddef.h>

// Loads only the selected neutral walk/run start, loop and stop clips from MISL.
bool MislMotionLoadGround(const char * path, char * error, size_t errorCapacity);

// Called from the player skeleton update hook. Never performs file I/O.
void MislMotionTick();

