#pragma once

#include <stddef.h>

// Loads only the selected neutral walk/run start, loop and stop clips from MISL.
bool MislMotionLoadGround(const char * path, char * error, size_t errorCapacity);

// Called from the player skeleton update hook. Never performs file I/O.
void MislMotionTick();

// User-tunable ground locomotion settings. Clip ranges are percentages of each MISL clip's usable frames.
enum MislMotionGroup { kMislIdle = 0, kMislWalk = 1, kMislRun = 2, kMislSprint = 3, kMislGroupCount = 4 };
enum MislMotionPhaseSetting { kMislStart = 0, kMislLoop = 1, kMislStop = 2, kMislTransition = 3, kMislPhaseCount = 4 };
enum { kMislDirectionCount = 8 };
struct MislMotionClipRange { bool enabled; float startPercent, endPercent; };
struct MislMotionSettings
{
	bool enabled[kMislGroupCount];
	float speed[kMislGroupCount][kMislPhaseCount];
	MislMotionClipRange clipRange[kMislGroupCount][kMislPhaseCount];
	float directionSmooth;
	bool tudmAltHandoff;
	float tudmHandoffSeconds;
	bool baseGaitWalk;
};
void MislMotionGetSettings(MislMotionSettings * settings);
void MislMotionSetGroupEnabled(int group, bool enabled);
void MislMotionSetPhaseSpeed(int group, int phase, float speed);
void MislMotionSetClipRange(int group, int phase, bool enabled, float startPercent, float endPercent);
void MislMotionSetBaseGaitWalk(bool walk);
void MislMotionSetDirectionSmooth(float seconds);
void MislMotionSaveSettings();
void MislMotionGetRuntimeInfo(char * out, size_t capacity);
void MislMotionGetClipName(int group, int phase, char * out, size_t capacity);

