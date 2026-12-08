#pragma once

#include <stddef.h>

// Loads only the selected neutral walk/run start, loop and stop clips from MISL.
bool MislMotionLoadGround(const char * path, char * error, size_t errorCapacity);

// Called from the player skeleton update hook. Never performs file I/O.
void MislMotionTick();

// User-tunable ground locomotion settings. Durations are seconds; speed is a playback multiplier.
enum MislMotionGroup { kMislIdle = 0, kMislWalk = 1, kMislRun = 2, kMislSprint = 3, kMislGroupCount = 4 };
enum MislMotionPhaseSetting { kMislStart = 0, kMislLoop = 1, kMislStop = 2, kMislTransition = 3, kMislPhaseCount = 4 };
struct MislMotionSettings
{
	bool enabled[kMislGroupCount];
	float speed[kMislGroupCount][kMislPhaseCount];
	float duration[kMislGroupCount][kMislPhaseCount];
	float directionSmooth;
	bool tudmAltHandoff;
	float tudmHandoffSeconds;
};
void MislMotionGetSettings(MislMotionSettings * settings);
void MislMotionSetGroupEnabled(int group, bool enabled);
void MislMotionSetPhase(int group, int phase, float speed, float duration);
void MislMotionSetDirectionSmooth(float seconds);
void MislMotionSaveSettings();
void MislMotionGetRuntimeInfo(char * out, size_t capacity);

