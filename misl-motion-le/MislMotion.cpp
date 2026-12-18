// MISLMotionLE - Motion Matching & Physics-Aware Ground Locomotion for Skyrim LE.
// Uses MislDatabase (compact MISL v1), MotionPhysics (spring trajectory, slope, lean, body yaw),
// MotionMatcher (10 Hz normalized 27-float FEAT search + speed matching), and SceneHooks (Inertialization + COM).

#include "MislMotion.h"
#include "MislDatabase.h"
#include "MotionPhysics.h"
#include "MotionMatcher.h"
#include "SceneHooks.h"
#include "Engine.h"
#include "Log.h"
#include "external/nlohmann/json.hpp"

#include <windows.h>
#include <shlobj.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

namespace
{
	using Json = nlohmann::json;

	MislDatabase g_db;
	MotionPhysics g_physics;
	MotionMatcher g_matcher;

	volatile LONG g_ready = 0;
	MislMotionSettings g_settings = {};
	volatile LONG g_settingsLock = 0;
	volatile LONG g_settingsInitialized = 0;
	char g_settingsPath[MAX_PATH] = { 0 };

	MislMotionTelemetry g_telemetry = {};
	volatile LONG g_telemetryLock = 0;

	float g_pose[MislDatabase::kCanonicalBones * MislDatabase::kFloatsPerBone];
	int g_poseKey = 1;
	int g_lastClipIndex = -1;
	bool g_wasActive = false;

	LARGE_INTEGER g_qpcFreq = {};
	LARGE_INTEGER g_qpcLast = {};
	bool g_qpcReady = false;

	// Interop & handoffs (TUDM, FreeClimbLE, SoftTargetLE, FreeRunLE)
	DWORD g_tudmYieldUntil = 0;
	bool g_altWasDown = false;
	typedef int (__cdecl * FreeClimbStateFn)();
	typedef int (__cdecl * SoftTargetHandoffFn)(float *, float *);
	volatile LONG g_interopState = 0;
	BSFixedString g_freeRunSlideVariable;
	volatile LONG g_freeRunSlideVariableState = 0;
	FreeClimbStateFn g_freeClimbState = NULL;
	SoftTargetHandoffFn g_softTargetHandoff = NULL;
	HMODULE g_freeClimbModule = NULL;
	HMODULE g_softTargetModule = NULL;
	bool g_wasFreeRunSliding = false;
	bool g_wasInteropYielding = false;
	const char * g_lastInteropYieldReason = NULL;
	DWORD g_lastMotionDiagnostic = 0;

	void LockSettings() { while(InterlockedExchange(&g_settingsLock, 1)) Sleep(0); }
	void UnlockSettings() { InterlockedExchange(&g_settingsLock, 0); }

	void LockTelemetry() { while(InterlockedExchange(&g_telemetryLock, 1)) Sleep(0); }
	void UnlockTelemetry() { InterlockedExchange(&g_telemetryLock, 0); }

	const char * GaitName(MislGait g)
	{
		switch(g)
		{
			case kGaitIdle: return "Idle";
			case kGaitWalk: return "Walk";
			case kGaitRun: return "Run";
			case kGaitSprint: return "Sprint";
			case kGaitTransition: return "Transition";
			default: return "None";
		}
	}

	const char * KindName(MislClipKind k)
	{
		switch(k)
		{
			case kKindIdle: return "idle";
			case kKindStart: return "start";
			case kKindLoop: return "loop";
			case kKindStop: return "stop";
			case kKindPivot: return "pivot";
			case kKindTurn: return "turn";
			case kKindTransition: return "transition";
			default: return "-";
		}
	}

	const char * TerrainName(MislTerrain t)
	{
		switch(t)
		{
			case kTerrainUphill: return "uphill";
			case kTerrainDownhill: return "downhill";
			default: return "level";
		}
	}

	bool IsRegularFile(const char * path)
	{
		const DWORD attr = GetFileAttributesA(path);
		return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
	}

	bool BuildPluginFilePath(const char * filename, char * out, size_t capacity)
	{
		char exePath[MAX_PATH] = { 0 };
		const DWORD length = GetModuleFileNameA(NULL, exePath, MAX_PATH);
		if(!length || length >= MAX_PATH) return false;
		char * slash = strrchr(exePath, '\\');
		if(!slash) return false;
		*slash = 0;
		return _snprintf_s(out, capacity, _TRUNCATE, "%s\\Data\\SKSE\\Plugins\\%s", exePath, filename) >= 0;
	}

	bool BuildDocumentsIniPath(char * out, size_t capacity)
	{
		char docs[MAX_PATH] = { 0 };
		if(SHGetFolderPathA(NULL, CSIDL_MYDOCUMENTS, NULL, SHGFP_TYPE_CURRENT, docs) != S_OK) return false;
		return _snprintf_s(out, capacity, _TRUNCATE, "%s\\My Games\\Skyrim\\SKSE\\MISLMotionLE.ini", docs) >= 0;
	}

	void SetDefaults()
	{
		for(int g = 0; g < kMislGroupCount; ++g)
		{
			g_settings.enabled[g] = true;
			for(int p = 0; p < kMislPhaseCount; ++p)
			{
				g_settings.speed[g][p] = 1.0f;
				g_settings.clipRange[g][p].enabled = false;
				g_settings.clipRange[g][p].startPercent = 0.0f;
				g_settings.clipRange[g][p].endPercent = 100.0f;
			}
		}
		g_settings.directionSmooth = 0.08f;
		g_settings.tudmAltHandoff = true;
		g_settings.tudmHandoffSeconds = 0.85f;
		g_settings.baseGaitWalk = false;

		g_settings.motionMatchingEnabled = false;
		g_settings.speedMatchingEnabled = true;
		g_settings.blendHalfLife = 0.12f;
		g_settings.accelerationSeconds = 0.18f;
		g_settings.turnDegreesPerSecond = 300.0f;
		g_settings.leanStrength = 0.0f;
		g_settings.slopeStrength = 0.0f;
		g_settings.rateMin = 0.85f;
		g_settings.rateMax = 1.15f;
		g_settings.searchHz = 10.0f;

		InterlockedExchange(&g_settingsInitialized, 1);
	}

	void TryLoadProfileJsonDefaults()
	{
		char profilePath[MAX_PATH] = { 0 };
		if(!BuildPluginFilePath("MISMotionMatching.profile.json", profilePath, sizeof(profilePath))) return;
		if(!IsRegularFile(profilePath)) return;

		HANDLE f = CreateFileA(profilePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if(f == INVALID_HANDLE_VALUE) return;
		DWORD sz = GetFileSize(f, NULL);
		if(sz == INVALID_FILE_SIZE || sz == 0 || sz > 1024 * 1024) { CloseHandle(f); return; }
		std::vector<char> buf(sz);
		DWORD got = 0;
		const bool ok = ReadFile(f, buf.data(), sz, &got, NULL) && got == sz;
		CloseHandle(f);
		if(!ok) return;

		try
		{
			const Json j = Json::parse(buf.begin(), buf.end());
			if(j.contains("blend_half_life")) g_settings.blendHalfLife = j["blend_half_life"].get<float>();
			if(j.contains("acceleration_seconds")) g_settings.accelerationSeconds = j["acceleration_seconds"].get<float>();
			if(j.contains("turn_degrees_per_second")) g_settings.turnDegreesPerSecond = j["turn_degrees_per_second"].get<float>();
			if(j.contains("search_hz")) g_settings.searchHz = j["search_hz"].get<float>();
			_MESSAGE("settings: loaded profile defaults from %s (blendHalfLife=%.3f accel=%.3f turn=%.1f searchHz=%.1f)",
				profilePath, g_settings.blendHalfLife, g_settings.accelerationSeconds, g_settings.turnDegreesPerSecond, g_settings.searchHz);
		}
		catch(...) {}
	}

	void LoadSettings(const char * path)
	{
		(void)path;
		LockSettings();
		SetDefaults();
		TryLoadProfileJsonDefaults();

		char gameIni[MAX_PATH] = { 0 }, documentsIni[MAX_PATH] = { 0 };
		const bool hasGamePath = BuildPluginFilePath("MISLMotionLE.ini", gameIni, sizeof(gameIni));
		const bool hasDocumentsPath = BuildDocumentsIniPath(documentsIni, sizeof(documentsIni));
		if(hasGamePath && (IsRegularFile(gameIni) || !hasDocumentsPath || !IsRegularFile(documentsIni)))
			strcpy_s(g_settingsPath, gameIni);
		else if(hasDocumentsPath)
			strcpy_s(g_settingsPath, documentsIni);

		const char * groups[kMislGroupCount] = { "Idle", "Walk", "Run", "Sprint" };
		const char * phases[kMislPhaseCount] = { "Start", "Loop", "Stop", "Transition" };
		for(int g = 0; g < kMislGroupCount; ++g)
		{
			g_settings.enabled[g] = GetPrivateProfileIntA(groups[g], "Enabled", g_settings.enabled[g] ? 1 : 0, g_settingsPath) != 0;
			for(int p = 0; p < kMislPhaseCount; ++p)
			{
				char key[64];
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sSpeed", phases[p]);
				g_settings.speed[g][p] = (float)GetPrivateProfileIntA(groups[g], key, 100, g_settingsPath) / 100.0f;
				MislMotionClipRange & range = g_settings.clipRange[g][p];
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimEnabled", phases[p]);
				range.enabled = GetPrivateProfileIntA(groups[g], key, 0, g_settingsPath) != 0;
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimStartPct", phases[p]);
				range.startPercent = (float)GetPrivateProfileIntA(groups[g], key, 0, g_settingsPath);
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimEndPct", phases[p]);
				range.endPercent = (float)GetPrivateProfileIntA(groups[g], key, 100, g_settingsPath);
				if(range.startPercent < 0.0f) range.startPercent = 0.0f;
				if(range.startPercent > 95.0f) range.startPercent = 95.0f;
				if(range.endPercent < range.startPercent + 5.0f) range.endPercent = range.startPercent + 5.0f;
				if(range.endPercent > 100.0f) range.endPercent = 100.0f;
			}
		}

		g_settings.directionSmooth = (float)GetPrivateProfileIntA("Direction", "SmoothMs", (int)(g_settings.directionSmooth * 1000.0f), g_settingsPath) / 1000.0f;
		g_settings.baseGaitWalk = GetPrivateProfileIntA("Controls", "BaseGaitWalk", 0, g_settingsPath) != 0;
		g_settings.tudmAltHandoff = GetPrivateProfileIntA("Compatibility", "TUDMAltHandoff", 1, g_settingsPath) != 0;
		g_settings.tudmHandoffSeconds = (float)GetPrivateProfileIntA("Compatibility", "TUDMAltHandoffMs", 850, g_settingsPath) / 1000.0f;
		if(g_settings.tudmHandoffSeconds < 0.25f) g_settings.tudmHandoffSeconds = 0.25f;
		if(g_settings.tudmHandoffSeconds > 2.0f) g_settings.tudmHandoffSeconds = 2.0f;

		g_settings.motionMatchingEnabled = GetPrivateProfileIntA("MotionMatching", "Enabled", g_settings.motionMatchingEnabled ? 1 : 0, g_settingsPath) != 0;
		g_settings.speedMatchingEnabled = GetPrivateProfileIntA("MotionMatching", "SpeedMatching", g_settings.speedMatchingEnabled ? 1 : 0, g_settingsPath) != 0;
		g_settings.blendHalfLife = (float)GetPrivateProfileIntA("MotionMatching", "BlendHalfLifeMs", (int)(g_settings.blendHalfLife * 1000.0f), g_settingsPath) / 1000.0f;
		g_settings.accelerationSeconds = (float)GetPrivateProfileIntA("MotionMatching", "AccelerationMs", (int)(g_settings.accelerationSeconds * 1000.0f), g_settingsPath) / 1000.0f;
		g_settings.turnDegreesPerSecond = (float)GetPrivateProfileIntA("MotionMatching", "TurnDegPerSec", (int)g_settings.turnDegreesPerSecond, g_settingsPath);
		g_settings.leanStrength = (float)GetPrivateProfileIntA("MotionMatching", "LeanStrengthPct", (int)(g_settings.leanStrength * 100.0f), g_settingsPath) / 100.0f;
		g_settings.slopeStrength = (float)GetPrivateProfileIntA("MotionMatching", "SlopeStrengthPct", (int)(g_settings.slopeStrength * 100.0f), g_settingsPath) / 100.0f;
		g_settings.rateMin = (float)GetPrivateProfileIntA("MotionMatching", "RateMinPct", (int)(g_settings.rateMin * 100.0f), g_settingsPath) / 100.0f;
		g_settings.rateMax = (float)GetPrivateProfileIntA("MotionMatching", "RateMaxPct", (int)(g_settings.rateMax * 100.0f), g_settingsPath) / 100.0f;
		g_settings.searchHz = (float)GetPrivateProfileIntA("MotionMatching", "SearchHz", (int)g_settings.searchHz, g_settingsPath);

		if(g_settings.blendHalfLife < 0.02f) g_settings.blendHalfLife = 0.02f;
		if(g_settings.blendHalfLife > 0.40f) g_settings.blendHalfLife = 0.40f;
		if(g_settings.leanStrength < 0.0f) g_settings.leanStrength = 0.0f;
		if(g_settings.leanStrength > 2.0f) g_settings.leanStrength = 2.0f;
		if(g_settings.slopeStrength < 0.0f) g_settings.slopeStrength = 0.0f;
		if(g_settings.slopeStrength > 2.0f) g_settings.slopeStrength = 2.0f;

		_MESSAGE("settings: INI=%s (MM=%d SpeedMatch=%d HalfLife=%.2fs Lean=%.2fx Slope=%.2fx)",
			g_settingsPath, g_settings.motionMatchingEnabled ? 1 : 0, g_settings.speedMatchingEnabled ? 1 : 0,
			g_settings.blendHalfLife, g_settings.leanStrength, g_settings.slopeStrength);
		UnlockSettings();
	}

	void SaveSettings()
	{
		if(!g_settingsPath[0]) return;
		const char * groups[kMislGroupCount] = { "Idle", "Walk", "Run", "Sprint" };
		const char * phases[kMislPhaseCount] = { "Start", "Loop", "Stop", "Transition" };
		char value[32], key[64];
		for(int g = 0; g < kMislGroupCount; ++g)
		{
			WritePrivateProfileStringA(groups[g], "Enabled", g_settings.enabled[g] ? "1" : "0", g_settingsPath);
			for(int p = 0; p < kMislPhaseCount; ++p)
			{
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sSpeed", phases[p]);
				_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.speed[g][p] * 100.0f + 0.5f));
				WritePrivateProfileStringA(groups[g], key, value, g_settingsPath);
				const MislMotionClipRange & range = g_settings.clipRange[g][p];
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimEnabled", phases[p]);
				WritePrivateProfileStringA(groups[g], key, range.enabled ? "1" : "0", g_settingsPath);
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimStartPct", phases[p]);
				_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(range.startPercent + 0.5f));
				WritePrivateProfileStringA(groups[g], key, value, g_settingsPath);
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimEndPct", phases[p]);
				_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(range.endPercent + 0.5f));
				WritePrivateProfileStringA(groups[g], key, value, g_settingsPath);
			}
		}
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.directionSmooth * 1000.0f + 0.5f));
		WritePrivateProfileStringA("Direction", "SmoothMs", value, g_settingsPath);
		WritePrivateProfileStringA("Controls", "BaseGaitWalk", g_settings.baseGaitWalk ? "1" : "0", g_settingsPath);
		WritePrivateProfileStringA("Compatibility", "TUDMAltHandoff", g_settings.tudmAltHandoff ? "1" : "0", g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.tudmHandoffSeconds * 1000.0f + 0.5f));
		WritePrivateProfileStringA("Compatibility", "TUDMAltHandoffMs", value, g_settingsPath);

		WritePrivateProfileStringA("MotionMatching", "Enabled", g_settings.motionMatchingEnabled ? "1" : "0", g_settingsPath);
		WritePrivateProfileStringA("MotionMatching", "SpeedMatching", g_settings.speedMatchingEnabled ? "1" : "0", g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.blendHalfLife * 1000.0f + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "BlendHalfLifeMs", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.accelerationSeconds * 1000.0f + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "AccelerationMs", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.turnDegreesPerSecond + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "TurnDegPerSec", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.leanStrength * 100.0f + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "LeanStrengthPct", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.slopeStrength * 100.0f + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "SlopeStrengthPct", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.rateMin * 100.0f + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "RateMinPct", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.rateMax * 100.0f + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "RateMaxPct", value, g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.searchHz + 0.5f));
		WritePrivateProfileStringA("MotionMatching", "SearchHz", value, g_settingsPath);
	}

	bool FreeRunSlideState(Actor * player, bool * variableFound)
	{
		if(!GetModuleHandleA("FreerunLE.dll"))
		{
			if(variableFound) *variableFound = false;
			return false;
		}
		LONG state = InterlockedCompareExchange(&g_freeRunSlideVariableState, 0, 0);
		if(state == 0 && InterlockedCompareExchange(&g_freeRunSlideVariableState, 1, 0) == 0)
		{
			CALL_MEMBER_FN(&g_freeRunSlideVariable, Set)("SkyParkourSliding");
			InterlockedExchange(&g_freeRunSlideVariableState, 2);
		}
		else while(InterlockedCompareExchange(&g_freeRunSlideVariableState, 0, 0) == 1) Sleep(0);

		bool sliding = false;
		const bool found = player && InterlockedCompareExchange(&g_freeRunSlideVariableState, 0, 0) == 2 &&
			Engine::GetGraphVariableBool((TESObjectREFR *)player, g_freeRunSlideVariable, sliding);
		if(variableFound) *variableFound = found;
		return found && sliding;
	}

	void ResolveInterop()
	{
		g_freeClimbModule = GetModuleHandleA("FreeClimbLE.dll");
		if(g_freeClimbModule) g_freeClimbState = (FreeClimbStateFn)GetProcAddress(g_freeClimbModule, "FreeClimbLE_GetTraversalState");
		g_softTargetModule = GetModuleHandleA("SoftTargetLE.dll");
		if(g_softTargetModule) g_softTargetHandoff = (SoftTargetHandoffFn)GetProcAddress(g_softTargetModule, "SoftTargetLE_GetParkourHandoff");
	}

	bool YieldToOtherMovement(UInt32 flags, const char ** reason)
	{
		if(reason) *reason = "none";
		if(InterlockedCompareExchange(&g_interopState, 1, 0) == 0)
		{
			ResolveInterop();
			InterlockedExchange(&g_interopState, 2);
		}
		else while(InterlockedCompareExchange(&g_interopState, 0, 0) == 1) Sleep(0);

		if(g_freeClimbModule && g_freeClimbState && g_freeClimbState() != 0)
		{
			if(reason) *reason = "FreeClimb-active";
			return true;
		}
		const bool forward = (flags & Engine::kFlag1_MovingForward) != 0 && (flags & Engine::kFlag1_MovingBack) == 0;
		const bool movingFast = (flags & (Engine::kFlag1_Running | Engine::kFlag1_Sprinting)) != 0;
		if(forward && movingFast && g_softTargetHandoff)
		{
			float distance = -1.0f, threshold = 0.0f;
			if(g_softTargetHandoff(&distance, &threshold) == 1)
			{
				if(reason) *reason = "SoftTarget-near-obstacle";
				return true;
			}
		}
		return false;
	}

	void LogInteropYield(bool yielding, const char * reason)
	{
		if(yielding)
		{
			if(!g_wasInteropYielding || !g_lastInteropYieldReason || strcmp(g_lastInteropYieldReason, reason) != 0)
				_MESSAGE("MISL handoff: yielding ground pose to %s", reason);
			g_wasInteropYielding = true;
			g_lastInteropYieldReason = reason;
		}
		else if(g_wasInteropYielding)
		{
			_MESSAGE("MISL handoff: %s ended; ground locomotion resumed", g_lastInteropYieldReason ? g_lastInteropYieldReason : "other movement");
			g_wasInteropYielding = false;
			g_lastInteropYieldReason = NULL;
		}
	}

	bool Eligible(Actor * player, UInt32 flags)
	{
		if(!player) return false;
		if(flags & (Engine::kFlag1_Sneaking | Engine::kFlag1_Swimming)) return false;
		if(Engine::LifeState(player) != Engine::kLifeState_Alive || Engine::AttackState(player) != 0 ||
			Engine::WeaponState(player) == Engine::kWeaponState_Drawn || Engine::SitSleepState(player) != 0) return false;
		return !Engine::PlayerIsInMidair();
	}

	void UpdateTelemetry(bool active, const char * handoff, const MotionPhysicsState & phys, const MotionMatchResult & match)
	{
		LockTelemetry();
		g_telemetry.ready = InterlockedCompareExchange(&g_ready, 0, 0) != 0;
		g_telemetry.active = active;
		_snprintf_s(g_telemetry.handoffReason, sizeof(g_telemetry.handoffReason), _TRUNCATE, "%s", handoff ? handoff : "none");
		g_telemetry.speedXY = phys.speedXY;
		g_telemetry.desiredSpeed = phys.desiredSpeed;
		g_telemetry.slopeDegrees = phys.slopeDegrees;
		g_telemetry.leanPitchDeg = phys.leanPitch * 57.2957795f;
		g_telemetry.leanRollDeg = phys.leanRoll * 57.2957795f;
		g_telemetry.bodyYawOffsetDeg = phys.bodyYawOffset * 57.2957795f;
		_snprintf_s(g_telemetry.terrainName, sizeof(g_telemetry.terrainName), _TRUNCATE, "%s", TerrainName(phys.terrain));

		const MislClipInfo * clip = active ? g_db.GetClip((uint32_t)match.clipIndex) : NULL;
		if(active && clip)
		{
			_snprintf_s(g_telemetry.clipId, sizeof(g_telemetry.clipId), _TRUNCATE, "%s", clip->id.c_str());
			_snprintf_s(g_telemetry.gaitName, sizeof(g_telemetry.gaitName), _TRUNCATE, "%s", GaitName(clip->gait));
			_snprintf_s(g_telemetry.kindName, sizeof(g_telemetry.kindName), _TRUNCATE, "%s", KindName(clip->kind));
			g_telemetry.frameIndex = (int)(match.frameA - clip->localStart);
			g_telemetry.frameCount = (int)clip->frameCount;
			g_telemetry.clipDuration = clip->duration;
			g_telemetry.playbackRate = match.playbackRate;
			g_telemetry.matchScore = match.matchScore;
			g_telemetry.queryMs = match.queryMs;
			g_telemetry.contactL = match.contactL;
			g_telemetry.contactR = match.contactR;
			g_telemetry.progressPct = clip->frameCount > 1 ? ((float)g_telemetry.frameIndex * 100.0f / (float)(clip->frameCount - 1)) : 0.0f;
		}
		else
		{
			_snprintf_s(g_telemetry.clipId, sizeof(g_telemetry.clipId), _TRUNCATE, "-");
			_snprintf_s(g_telemetry.gaitName, sizeof(g_telemetry.gaitName), _TRUNCATE, "%s", GaitName(phys.desiredGait));
			_snprintf_s(g_telemetry.kindName, sizeof(g_telemetry.kindName), _TRUNCATE, "idle");
			g_telemetry.frameIndex = 0;
			g_telemetry.frameCount = 0;
			g_telemetry.clipDuration = 0.0f;
			g_telemetry.playbackRate = 0.0f;
			g_telemetry.matchScore = 0.0f;
			g_telemetry.queryMs = 0.0f;
			g_telemetry.contactL = 0.0f;
			g_telemetry.contactR = 0.0f;
			g_telemetry.progressPct = 0.0f;
		}
		UnlockTelemetry();
	}
}

bool MislMotionLoadGround(const char * path, char * error, size_t errorCapacity)
{
	LoadSettings(path);
	if(error && errorCapacity) error[0] = 0;
	if(!path)
	{
		if(error && errorCapacity) _snprintf_s(error, errorCapacity, _TRUNCATE, "invalid MISL path");
		return false;
	}

	if(!g_db.Load(path, error, errorCapacity))
		return false;

	const std::vector<std::string> & names = g_db.BoneNames();
	std::vector<const char *> namePtrs(names.size());
	for(size_t i = 0; i < names.size(); ++i) namePtrs[i] = names[i].c_str();

	if(!SceneHooksConfigureBoneCatalog((int)names.size(), namePtrs.data(), g_db.BoneRest().data()))
	{
		if(error && errorCapacity) _snprintf_s(error, errorCapacity, _TRUNCATE, "could not configure bone catalog in SceneHooks");
		return false;
	}

	g_physics.Reset();
	g_matcher.Reset();
	InterlockedExchange(&g_ready, 1);

	_MESSAGE("MISL ground: loaded %u clips (%u samples @ %.1f Hz, FEAT=%d NORM=%d)",
		g_db.ClipCount(), g_db.SampleCount(), g_db.SampleRate(), g_db.HasFeatures() ? 1 : 0, g_db.HasNorm() ? 1 : 0);
	return true;
}

void MislMotionTick()
{
	if(!InterlockedCompareExchange(&g_ready, 0, 0)) return;

	if(!g_qpcReady)
	{
		QueryPerformanceFrequency(&g_qpcFreq);
		QueryPerformanceCounter(&g_qpcLast);
		g_qpcReady = true;
	}
	LARGE_INTEGER nowQpc;
	QueryPerformanceCounter(&nowQpc);
	float dt = (float)((double)(nowQpc.QuadPart - g_qpcLast.QuadPart) / (double)g_qpcFreq.QuadPart);
	g_qpcLast = nowQpc;
	if(!(dt > 0.0f)) dt = 0.016667f;
	if(dt > 0.05f) dt = 0.05f;

	MislMotionSettings settings;
	LockSettings(); settings = g_settings; UnlockSettings();

	Actor * player = Engine::Player();
	const UInt32 flags = player ? Engine::ActorFlags1(player) : 0;
	const DWORD nowMs = GetTickCount();

	// 1. TUDM Alt-dodge handoff
	const bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
	if(settings.tudmAltHandoff && altDown && !g_altWasDown)
	{
		g_tudmYieldUntil = nowMs + (DWORD)(settings.tudmHandoffSeconds * 1000.0f);
		_MESSAGE("MISL handoff: Alt input detected; yielding pose for %u ms for TUDM dodge", (unsigned)(settings.tudmHandoffSeconds * 1000.0f));
	}
	g_altWasDown = altDown;
	const bool tudmYield = settings.tudmAltHandoff && g_tudmYieldUntil != 0 && (LONG)(g_tudmYieldUntil - nowMs) > 0;
	if(g_tudmYieldUntil && !tudmYield) g_tudmYieldUntil = 0;

	// 2. FreeRun / FreeClimb / SoftTarget / Eligibility checks
	bool slideVariableFound = false;
	const bool freeRunSliding = FreeRunSlideState(player, &slideVariableFound);
	const bool eligible = Eligible(player, flags);
	const char * handoffReason = "none";
	const bool interopYield = eligible && !tudmYield && !freeRunSliding && YieldToOtherMovement(flags, &handoffReason);

	if(tudmYield) handoffReason = "TUDM-Alt";
	else if(freeRunSliding) handoffReason = "FreeRun-slide";

	SceneHooksSetExitBlend(tudmYield ? 0.06f : 0.22f);
	SceneHooksSetInertialHalfLife(settings.blendHalfLife);

	const bool allowPose = eligible && !tudmYield && !freeRunSliding && !interopYield;
	if(interopYield) LogInteropYield(true, handoffReason);
	else LogInteropYield(false, NULL);

	if(freeRunSliding && !g_wasFreeRunSliding)
		_MESSAGE("MISL handoff: FreeRun SkyParkourSliding active; releasing pose");
	g_wasFreeRunSliding = freeRunSliding;

	// 3. Update Physics (velocity, spring trajectory, slope, lean, body yaw)
	MotionPhysicsParams physParams = {};
	physParams.accelerationHalfLife = settings.accelerationSeconds;
	physParams.angularHalfLife = settings.blendHalfLife;
	physParams.turnDegreesPerSecond = settings.turnDegreesPerSecond;
	physParams.maxSlopeDegrees = 45.0f;
	physParams.idleSpeedThreshold = 20.0f;
	physParams.leanStrength = settings.leanStrength;
	physParams.slopeStrength = settings.slopeStrength;
	physParams.baseGaitWalk = settings.baseGaitWalk;

	g_physics.Update(dt, physParams, allowPose);
	const MotionPhysicsState & phys = g_physics.State();

	// Treat sheathed ("normal") movement like unsheathed combat strafing using verified LE 1.9.32 offsets:
	// clear ThirdPersonState flags bit 0x20 (+0x7C), set FreeRotationEnabled bool (+0xB4) = false,
	// transfer any FreeRotation X (+0xAC) into Actor::rot.z (+0x30) and zero FreeRotation X.
	float diagRotZ = 0.0f, diagFreeRotX = 0.0f;
	UInt32 diagTpsFlags = 0;
	int diagTpsFree = -1;
	if(player && Engine::ActorIsBuilt(player))
		diagRotZ = Engine::Rotation((TESObjectREFR *)player).z;
	if(allowPose && phys.hasInput && !Engine::AutoMove() && player && Engine::ActorIsBuilt(player))
	{
		void * camState = Engine::CameraState();
		if(camState && Engine::CameraStateID(camState) == Engine::kCameraState_ThirdPerson &&
			Engine::Readable(camState, Engine::ThirdPerson::kFreeRotationEnabled + 1))
		{
			UInt32 * tpsFlags = (UInt32 *)((UInt8 *)camState + Engine::ThirdPerson::kFlags);
			bool * freeRotEnabled = (bool *)((UInt8 *)camState + Engine::ThirdPerson::kFreeRotationEnabled);
			float * freeRot = (float *)((UInt8 *)camState + Engine::ThirdPerson::kFreeRotation);

			if(*tpsFlags & Engine::ThirdPerson::kFlag_FreeRotation)
				*tpsFlags &= ~Engine::ThirdPerson::kFlag_FreeRotation;
			if(*freeRotEnabled)
				*freeRotEnabled = false;

			diagFreeRotX = freeRot[0];
			if(freeRot[0] == freeRot[0] && fabsf(freeRot[0]) > 1e-4f && fabsf(freeRot[0]) < 12.6f)
			{
				constexpr float kPi = 3.14159265359f;
				constexpr float kTwoPi = 6.28318530718f;
				float delta = freeRot[0];
				while(delta > kPi) delta -= kTwoPi;
				while(delta < -kPi) delta += kTwoPi;
				NiPoint3 & rot = Engine::Rotation((TESObjectREFR *)player);
				float camYaw = rot.z + delta;
				while(camYaw < 0.0f) camYaw += kTwoPi;
				while(camYaw >= kTwoPi) camYaw -= kTwoPi;
				rot.z = camYaw;
				freeRot[0] = 0.0f;
				diagRotZ = camYaw;
			}
			diagTpsFlags = *tpsFlags;
			diagTpsFree = *freeRotEnabled ? 1 : 0;
		}
	}

	if(!allowPose)
	{
		if(g_wasActive)
		{
			SceneHooksSetPose(false, NULL, 0, settings.blendHalfLife, false);
			SceneHooksSetBodyPhysics(0.0f, 0.0f, 0.0f);
			SceneHooksSetFootPhysics(0.0f, 0.0f, 0.0f, 0.0f);
			g_matcher.Reset();
			g_wasActive = false;
		}
		MotionMatchResult emptyMatch = {};
		UpdateTelemetry(false, handoffReason, phys, emptyMatch);
		return;
	}

	// 4. Populate per-group, per-phase speed multipliers & trims (Start/Loop/Stop/Transition)
	MotionMatcherParams matchParams = {};
	matchParams.motionMatchingEnabled = settings.motionMatchingEnabled;
	matchParams.speedMatchingEnabled = settings.speedMatchingEnabled;
	matchParams.searchHz = settings.searchHz;
	matchParams.rateMin = settings.rateMin;
	matchParams.rateMax = settings.rateMax;
	for(int g = 0; g < kMislGroupCount; ++g)
	{
		matchParams.groupEnabled[g] = settings.enabled[g];
		for(int p = 0; p < kMislPhaseCount; ++p)
		{
			matchParams.phaseConfig[g][p].speedMult = settings.speed[g][p];
			matchParams.phaseConfig[g][p].trimEnabled = settings.clipRange[g][p].enabled;
			matchParams.phaseConfig[g][p].trimStartPct = settings.clipRange[g][p].startPercent;
			matchParams.phaseConfig[g][p].trimEndPct = settings.clipRange[g][p].endPercent;
		}
	}

	// 5. Run Motion Matcher
	MotionMatchResult match = g_matcher.Tick(g_db, phys, matchParams, dt);

	if(!match.active || !g_db.InterpolatePose(match.frameA, match.frameB, match.alpha, g_pose))
	{
		if(g_wasActive)
		{
			SceneHooksSetPose(false, NULL, 0, settings.blendHalfLife, false);
			SceneHooksSetBodyPhysics(0.0f, 0.0f, 0.0f);
			SceneHooksSetFootPhysics(0.0f, 0.0f, 0.0f, 0.0f);
			g_wasActive = false;
		}
		UpdateTelemetry(false, "none", phys, match);
		return;
	}

	if(match.clipIndex != g_lastClipIndex || match.discontinuity)
	{
		++g_poseKey;
		g_lastClipIndex = match.clipIndex;
	}

	if(settings.leanStrength > 0.01f || settings.slopeStrength > 0.01f)
		SceneHooksSetBodyPhysics(phys.leanPitch, phys.leanRoll, phys.bodyYawOffset);
	else
		SceneHooksSetBodyPhysics(0.0f, 0.0f, 0.0f);
	SceneHooksSetFootPhysics(phys.comDrop, phys.anklePitchBias, phys.footCompression, phys.groundSpeedRatio);
	SceneHooksSetPose(true, g_pose, g_poseKey, settings.blendHalfLife, match.discontinuity);
	g_wasActive = true;

	UpdateTelemetry(true, "none", phys, match);

	if(nowMs - g_lastMotionDiagnostic >= 2000)
	{
		g_lastMotionDiagnostic = nowMs;
		const MislClipInfo * c = g_db.GetClip((uint32_t)match.clipIndex);
		float fkZ = 0.0f, yawCS = 0.0f;
		SceneHooksGetFootDiag(&fkZ, &yawCS);
		_MESSAGE("MISL MM: clip=%s speed=%.1f/%.1f rate=%.2fx slope=%.1fdeg(%s) lean=(%.1f,%.1f) rotZ=%.1f freeX=%.2f tps=0x%X/%d fkZ=%.2f drop=%.2f yawCS=%.1f score=%.3f",
			c ? c->id.c_str() : "-", phys.speedXY, phys.desiredSpeed, match.playbackRate,
			phys.slopeDegrees, TerrainName(phys.terrain),
			phys.leanPitch * 57.2958f, phys.leanRoll * 57.2958f,
			diagRotZ * 57.2958f, diagFreeRotX, diagTpsFlags, diagTpsFree,
			fkZ, phys.comDrop, yawCS, match.matchScore);
	}
}

void MislMotionGetSettings(MislMotionSettings * settings)
{
	if(!settings) return;
	if(!InterlockedCompareExchange(&g_settingsInitialized, 0, 0)) { LockSettings(); if(!g_settingsInitialized) SetDefaults(); UnlockSettings(); }
	LockSettings(); *settings = g_settings; UnlockSettings();
}

void MislMotionSetGroupEnabled(int group, bool enabled)
{
	if(group < 0 || group >= kMislGroupCount) return;
	LockSettings(); g_settings.enabled[group] = enabled; UnlockSettings();
}

void MislMotionSetPhaseSpeed(int group, int phase, float speed)
{
	if(group < 0 || group >= kMislGroupCount || phase < 0 || phase >= kMislPhaseCount) return;
	if(speed < 0.25f) speed = 0.25f; if(speed > 2.5f) speed = 2.5f;
	LockSettings(); g_settings.speed[group][phase] = speed; UnlockSettings();
}

void MislMotionSetClipRange(int group, int phase, bool enabled, float first, float last)
{
	if(group < 0 || group >= kMislGroupCount || phase < 0 || phase >= kMislPhaseCount) return;
	if(first < 0.0f) first = 0.0f; if(first > 95.0f) first = 95.0f;
	if(last < first + 5.0f) last = first + 5.0f; if(last > 100.0f) last = 100.0f;
	LockSettings();
	MislMotionClipRange & r = g_settings.clipRange[group][phase];
	r.enabled = enabled; r.startPercent = first; r.endPercent = last;
	UnlockSettings();
}

void MislMotionSetBaseGaitWalk(bool walk)
{
	LockSettings(); g_settings.baseGaitWalk = walk; UnlockSettings();
}

void MislMotionSetDirectionSmooth(float seconds)
{
	if(seconds < 0.0f) seconds = 0.0f; if(seconds > 1.5f) seconds = 1.5f;
	LockSettings(); g_settings.directionSmooth = seconds; UnlockSettings();
}

void MislMotionSetMotionMatching(bool enabled)
{
	LockSettings(); g_settings.motionMatchingEnabled = enabled; UnlockSettings();
}

void MislMotionSetSpeedMatching(bool enabled)
{
	LockSettings(); g_settings.speedMatchingEnabled = enabled; UnlockSettings();
}

void MislMotionSetBlendHalfLife(float seconds)
{
	if(seconds < 0.02f) seconds = 0.02f; if(seconds > 0.40f) seconds = 0.40f;
	LockSettings(); g_settings.blendHalfLife = seconds; UnlockSettings();
}

void MislMotionSetLeanStrength(float strength)
{
	if(strength < 0.0f) strength = 0.0f; if(strength > 2.0f) strength = 2.0f;
	LockSettings(); g_settings.leanStrength = strength; UnlockSettings();
}

void MislMotionSetSlopeStrength(float strength)
{
	if(strength < 0.0f) strength = 0.0f; if(strength > 2.0f) strength = 2.0f;
	LockSettings(); g_settings.slopeStrength = strength; UnlockSettings();
}

void MislMotionSetTurnSpeed(float degPerSec)
{
	if(degPerSec < 90.0f) degPerSec = 90.0f; if(degPerSec > 720.0f) degPerSec = 720.0f;
	LockSettings(); g_settings.turnDegreesPerSecond = degPerSec; UnlockSettings();
}

void MislMotionSaveSettings()
{
	LockSettings(); SaveSettings(); UnlockSettings();
}

void MislMotionGetTelemetry(MislMotionTelemetry * out)
{
	if(!out) return;
	LockTelemetry(); *out = g_telemetry; UnlockTelemetry();
}

void MislMotionGetRuntimeInfo(char * out, size_t capacity)
{
	if(!out || !capacity) return;
	MislMotionTelemetry t;
	MislMotionGetTelemetry(&t);

	if(!t.ready)
	{
		_snprintf_s(out, capacity, _TRUNCATE, "MISL a carregar\nA aguardar DataLoaded");
		return;
	}
	if(!t.active)
	{
		_snprintf_s(out, capacity, _TRUNCATE, "Grafo nativo (%s) | Vel: %.0f u/s | Slope: %.1f deg\nSem clip MISL ativo",
			t.handoffReason, t.speedXY, t.slopeDegrees);
		return;
	}
	_snprintf_s(out, capacity, _TRUNCATE,
		"%s / %s / %s | Vel: %.0f u/s | Rate: %.2fx\n%s\nSlope: %.1f deg | Lean: P%.1f R%.1f | YawOff: %.1f | MM: %.2f (%.2fms)\nFrame %d / %d | %d%%",
		t.gaitName, t.kindName, t.terrainName, t.speedXY, t.playbackRate,
		t.clipId,
		t.slopeDegrees, t.leanPitchDeg, t.leanRollDeg, t.bodyYawOffsetDeg, t.matchScore, t.queryMs,
		t.frameIndex, t.frameCount, (int)(t.progressPct + 0.5f));
}

void MislMotionGetClipName(int group, int phase, char * out, size_t capacity)
{
	if(!out || !capacity) return;
	if(!InterlockedCompareExchange(&g_ready, 0, 0)) { _snprintf_s(out, capacity, _TRUNCATE, "MISL a carregar"); return; }

	MislMotionTelemetry t;
	MislMotionGetTelemetry(&t);
	if(t.active && t.clipId[0] && t.clipId[0] != '-')
	{
		_snprintf_s(out, capacity, _TRUNCATE, "%s", t.clipId);
		return;
	}

	MislGait g = kGaitRun;
	if(group == kMislIdle) g = kGaitIdle;
	else if(group == kMislWalk) g = kGaitWalk;
	else if(group == kMislSprint) g = kGaitSprint;

	MislClipKind k = kKindLoop;
	if(phase == kMislStart) k = kKindStart;
	else if(phase == kMislStop) k = kKindStop;
	else if(phase == kMislTransition) k = kKindTransition;

	const int idx = g_db.FindFallbackClip(g, k, kDirF);
	const MislClipInfo * c = idx >= 0 ? g_db.GetClip((uint32_t)idx) : NULL;
	if(c) _snprintf_s(out, capacity, _TRUNCATE, "%s", c->id.c_str());
	else _snprintf_s(out, capacity, _TRUNCATE, "Clip indisponivel");
}
