#pragma once

#include <stddef.h>

// Loads the ground locomotion clips & motion matching database from MISL v1.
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

	// Motion Matching & Physics parameters (from MISMotionMatching.profile.json / MISLMotionLE.ini)
	bool motionMatchingEnabled;
	bool speedMatchingEnabled;
	float blendHalfLife;
	float accelerationSeconds;
	float turnDegreesPerSecond;
	float leanStrength;
	float slopeStrength;
	float rateMin;
	float rateMax;
	float searchHz;
};

struct MislMotionTelemetry
{
	bool ready;
	bool active;
	char clipId[96];
	char gaitName[24];
	char kindName[24];
	char terrainName[16];
	char handoffReason[48];
	int frameIndex;
	int frameCount;
	float clipDuration;
	float playbackRate;
	float speedXY;
	float desiredSpeed;
	float slopeDegrees;
	float leanPitchDeg;
	float leanRollDeg;
	float bodyYawOffsetDeg;
	float matchScore;
	float queryMs;
	float contactL;
	float contactR;
	float progressPct;
};

void MislMotionGetSettings(MislMotionSettings * settings);
void MislMotionSetGroupEnabled(int group, bool enabled);
void MislMotionSetPhaseSpeed(int group, int phase, float speed);
void MislMotionSetClipRange(int group, int phase, bool enabled, float startPercent, float endPercent);
void MislMotionSetBaseGaitWalk(bool walk);
void MislMotionSetDirectionSmooth(float seconds);

void MislMotionSetMotionMatching(bool enabled);
void MislMotionSetSpeedMatching(bool enabled);
void MislMotionSetBlendHalfLife(float seconds);
void MislMotionSetLeanStrength(float strength);
void MislMotionSetSlopeStrength(float strength);
void MislMotionSetTurnSpeed(float degPerSec);

void MislMotionSaveSettings();
void MislMotionGetRuntimeInfo(char * out, size_t capacity);
void MislMotionGetClipName(int group, int phase, char * out, size_t capacity);
void MislMotionGetTelemetry(MislMotionTelemetry * out);
