// Private ground-locomotion prototype. Reads selected pose ranges directly from MISL v1.
// The MISL resource itself is supplied separately and is never copied into the repository/package.

#include "MislMotion.h"
#include "CanonicalSkeleton.h"
#include "MislReader.h"
#include "SceneHooks.h"
#include "Engine.h"
#include "Log.h"
#include "skse/SafeWrite.h"
#include "external/nlohmann/json.hpp"

#include <windows.h>
#include <shlobj.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <stdexcept>
#include <vector>

namespace
{
	using Json = nlohmann::json;
	enum { kGaits = 3, kKinds = 3, kDirs = 8, kBones = 126, kFloatsPerBone = 10 };
	enum Kind { kStart, kLoop, kStop };
	enum Direction { kForward, kForwardLeft, kForwardRight, kBack, kBackLeft, kBackRight, kLeft, kRight };
	enum PlayerPhase { kPhaseIdle, kPhaseStart, kPhaseLoop, kPhaseStop, kPhaseTransition };
	enum { kTransitionKind = 3, kTransRunToSprint = 0, kTransWalkToSprint = 1, kTransSprintToRun = 2, kTransitionCount = 3 };

	struct Section { char tag[5]; uint64_t offset, length; };
	struct MotionClip
	{
		std::string id;
		std::vector<float> poses;
		std::vector<float> gaitPhase;
		std::vector<float> contactLeft;
		std::vector<float> contactRight;
		// Opaque per-sample MISL controls/features. They are used only to rank
		// equivalent transition frames; they never write actor root motion.
		std::vector<unsigned char> flags;
		std::vector<float> yawSignal;
		std::vector<float> features;
		unsigned frameCount;
		float sampleRate;
		bool loop;
		MotionClip() : frameCount(0), sampleRate(0.0f), loop(false) {}
	};

	Section g_flagSection = {}, g_yawSection = {}, g_featSection = {};
	bool g_physicsSectionsReady = false;
	float g_yawStdDev = 1.0f;
	float g_featStdDev[27] = {};

	MotionClip g_clips[kGaits][kKinds][kDirs];
	MotionClip g_transitions[kTransitionCount];
	volatile LONG g_ready = 0;
	volatile LONG g_sprintClipsReady = 0;
	volatile LONG g_shiftHeld = 0;
	MislMotionSettings g_settings = {};
	volatile LONG g_settingsLock = 0;
	volatile LONG g_settingsInitialized = 0;
	char g_settingsPath[MAX_PATH] = { 0 };
	float g_pose[kBones * kFloatsPerBone];
	PlayerPhase g_phase = kPhaseIdle;
	int g_activeGait = -1, g_activeDir = -1, g_activeKind = -1;
	int g_activeTransition = -1;
	DWORD g_phaseStart = 0;
	float g_phaseBlend = 0.18f;
	float g_smoothedDirection = 0.0f, g_directionFrom = 0.0f, g_directionTo = 0.0f;
	DWORD g_directionBlendStart = 0;
	float g_directionBlendDuration = 0.0f;
	float g_directionStepBlendSeconds = 0.12f;
	int g_directionTarget = -1;
	bool g_directionInitialized = false;
	int g_keyboardLatchedDirection = -1;
	DWORD g_lastKeyboardSeen = 0;
	bool g_keyboardSourceActive = false;
	float g_loopOffsetFrame = 0.0f;
	int g_poseKey = 0;
	DWORD g_tudmYieldUntil = 0;
	bool g_altWasDown = false;
	typedef int (__cdecl * FreeClimbStateFn)();
	typedef int (__cdecl * SoftTargetHandoffFn)(float *, float *);
	volatile LONG g_interopState = 0; // 0 = not checked, 1 = resolving, 2 = resolved
	BSFixedString g_freeRunSlideVariable;
	volatile LONG g_freeRunSlideVariableState = 0;
	DWORD g_lastMotionDiagnostic = 0;
	DWORD g_lastLoopClockStart = 0;
	unsigned g_lastLoopClockIndex = 0xFFFFFFFFu;
	std::string g_lastLoopClockClip;
	const char * g_directionSource = "actor-flags";
	bool g_wasFreeRunSliding = false;
	bool g_wasInteropYielding = false;
	const char * g_lastInteropYieldReason = NULL;
	FreeClimbStateFn g_freeClimbState = NULL;
	SoftTargetHandoffFn g_softTargetHandoff = NULL;
	HMODULE g_freeClimbModule = NULL;
	HMODULE g_softTargetModule = NULL;
	const char * PhaseName(PlayerPhase phase)
	{
		switch(phase)
		{
			case kPhaseStart: return "start";
			case kPhaseLoop: return "loop";
			case kPhaseStop: return "stop";
			case kPhaseTransition: return "transition";
			default: return "idle";
		}
	}

	bool FreeRunSlideState(Actor * player, bool * variableFound)
	{
		// Avoid querying an animation-graph variable when FreeRun is not loaded.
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
		else
		{
			while(InterlockedCompareExchange(&g_freeRunSlideVariableState, 0, 0) == 1) Sleep(0);
		}

		bool sliding = false;
		const bool found = player && InterlockedCompareExchange(&g_freeRunSlideVariableState, 0, 0) == 2 &&
			Engine::GetGraphVariableBool((TESObjectREFR *)player, g_freeRunSlideVariable, sliding);
		if(variableFound) *variableFound = found;
		return found && sliding;
	}

	void LogMotionDiagnostic(UInt32 flags, bool eligible, bool graphVariableFound, bool sliding, const char * handoff = "none")
	{
		const DWORD now = GetTickCount();
		if(now - g_lastMotionDiagnostic < 1000) return;
		g_lastMotionDiagnostic = now;
		const char * clip = "-";
		const char * effectiveGait = g_activeGait == 0 ? "walk" : (g_activeGait == 1 ? "run" : (g_activeGait == 2 ? "sprint" : "none"));
		if(g_phase == kPhaseTransition && g_activeTransition >= 0 && g_activeTransition < kTransitionCount)
			clip = g_transitions[g_activeTransition].id.c_str();
		else if(g_activeGait >= 0 && g_activeGait < kGaits && g_activeKind >= 0 && g_activeKind < kKinds && g_activeDir >= 0 && g_activeDir < kDirs)
			clip = g_clips[g_activeGait][g_activeKind][g_activeDir].id.c_str();
		_MESSAGE("MISL state: flags=%08X runBit=%d walkBit=%d sprintBit=%d shift=%d effective=%s dirSource=%s eligible=%d FreeRun.SkyParkourSliding=%s/%d handoff=%s phase=%s gait=%d dir=%d clip=%s poseRequested=%d sceneMode=%d",
			flags, (flags & Engine::kFlag1_Running) ? 1 : 0, (flags & Engine::kFlag1_Walking) ? 1 : 0, (flags & Engine::kFlag1_Sprinting) ? 1 : 0, InterlockedCompareExchange(&g_shiftHeld,0,0), effectiveGait,
			g_directionSource, eligible ? 1 : 0, graphVariableFound ? "read" : "unavailable", sliding ? 1 : 0,
			handoff, PhaseName(g_phase), g_activeGait, g_activeDir, clip, SceneHooksPoseRequested() ? 1 : 0, SceneHooksPoseMode());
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

	void ResolveInterop()
	{
		g_freeClimbModule = GetModuleHandleA("FreeClimbLE.dll");
		if(g_freeClimbModule) g_freeClimbState = (FreeClimbStateFn)GetProcAddress(g_freeClimbModule, "FreeClimbLE_GetTraversalState");
		g_softTargetModule = GetModuleHandleA("SoftTargetLE.dll");
		if(g_softTargetModule) g_softTargetHandoff = (SoftTargetHandoffFn)GetProcAddress(g_softTargetModule, "SoftTargetLE_GetParkourHandoff");
		if(g_freeClimbModule) _MESSAGE("interop: FreeClimbLE detected; traversal-state API %s", g_freeClimbState ? "available" : "missing; ground locomotion will remain enabled");
		if(g_softTargetModule) _MESSAGE("interop: SoftTargetLE detected; parkour-handoff API %s", g_softTargetHandoff ? "available" : "missing; no handoff will be used");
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
		if(g_freeClimbModule)
		{
			// A missing optional API must not disable ground locomotion altogether.
			// Disable FreeClimb for the isolated playback test if the API is absent.
			if(g_freeClimbState && g_freeClimbState() != 0)
			{
				if(reason) *reason = "FreeClimb-active";
				return true;
			}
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

	uint32_t U32(const unsigned char * p)
	{
		return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	}

	uint64_t U64(const unsigned char * p)
	{
		uint64_t v = 0;
		for(int i = 7; i >= 0; --i) v = (v << 8) | p[i];
		return v;
	}

	bool ReadAt(HANDLE file, uint64_t offset, void * out, DWORD bytes)
	{
		LARGE_INTEGER pos; pos.QuadPart = (LONGLONG)offset;
		if(!SetFilePointerEx(file, pos, NULL, FILE_BEGIN)) return false;
		DWORD got = 0;
		return ReadFile(file, out, bytes, &got, NULL) && got == bytes;
	}

	void ErrorText(char * out, size_t cap, const char * message)
	{
		if(out && cap) _snprintf_s(out, cap, _TRUNCATE, "%s", message ? message : "unknown error");
	}

	bool ReadSections(HANDLE file, uint64_t fileBytes, std::vector<Section> * sections)
	{
		unsigned char h[12] = { 0 };
		if(!ReadAt(file, 0, h, sizeof(h)) || memcmp(h, "MISL", 4) != 0 || U32(h + 4) != 1) return false;
		const uint32_t count = U32(h + 8);
		if(!count || count > 64 || 12ULL + (uint64_t)count * 20 > fileBytes) return false;
		std::vector<unsigned char> d((size_t)count * 20);
		if(!ReadAt(file, 12, d.data(), (DWORD)d.size())) return false;
		sections->clear(); sections->reserve(count);
		for(uint32_t i = 0; i < count; ++i)
		{
			const unsigned char * e = d.data() + (size_t)i * 20;
			Section s = {};
			memcpy(s.tag, e, 4); s.tag[4] = 0;
			s.offset = U64(e + 4); s.length = U64(e + 12);
			if(s.offset > fileBytes || s.length > fileBytes - s.offset) return false;
			sections->push_back(s);
		}
		return true;
	}

	const Section * FindSection(const std::vector<Section> & sections, const char * tag)
	{
		for(size_t i = 0; i < sections.size(); ++i) if(strcmp(sections[i].tag, tag) == 0) return &sections[i];
		return NULL;
	}

	// Baseline the raw per-sample fields before assigning semantics to them.
	// This records distributions only; it deliberately does not treat FEAT columns
	// as foot contacts or YAWR as actor heading without evidence from the format.
	bool ProfilePhysicsSections(HANDLE file, const Section & flag, const Section & yaw, const Section & feat, uint64_t samples)
	{
		if(flag.length != samples || yaw.length != samples * 4 || feat.length != samples * 108) return false;
		uint64_t flagCounts[256] = {};
		uint64_t flagBits[8] = {};
		uint64_t yawFinite = 0, yawInvalid = 0;
		double yawMin = 1.0e300, yawMax = -1.0e300, yawSum = 0.0, yawSumSq = 0.0;
		double featMin[27], featMax[27], featSum[27] = {}, featSumSq[27] = {};
		uint64_t featFinite[27] = {};
		for(int i = 0; i < 27; ++i) { featMin[i] = 1.0e300; featMax[i] = -1.0e300; }
		const uint64_t chunkSamples = 2048;
		std::vector<unsigned char> flagBuf, yawBuf, featBuf;
		try { flagBuf.resize((size_t)chunkSamples); yawBuf.resize((size_t)chunkSamples * 4); featBuf.resize((size_t)chunkSamples * 108); }
		catch(...) { return false; }
		for(uint64_t base = 0; base < samples; base += chunkSamples)
		{
			const DWORD n = (DWORD)((samples - base) < chunkSamples ? (samples - base) : chunkSamples);
			if(!ReadAt(file, flag.offset + base, flagBuf.data(), n) ||
				!ReadAt(file, yaw.offset + base * 4, yawBuf.data(), n * 4) ||
				!ReadAt(file, feat.offset + base * 108, featBuf.data(), n * 108)) return false;
			for(DWORD s = 0; s < n; ++s)
			{
				const unsigned char bits = flagBuf[s]; ++flagCounts[bits];
				for(int bit = 0; bit < 8; ++bit) if(bits & (1u << bit)) ++flagBits[bit];
				float y = 0.0f; memcpy(&y, yawBuf.data() + (size_t)s * 4, 4);
				if(y == y && fabsf(y) < 1.0e20f) { if(y < yawMin) yawMin = y; if(y > yawMax) yawMax = y; yawSum += y; yawSumSq += (double)y * y; ++yawFinite; } else ++yawInvalid;
				for(int column = 0; column < 27; ++column)
				{
					float v = 0.0f; memcpy(&v, featBuf.data() + ((size_t)s * 27 + column) * 4, 4);
					if(v == v && fabsf(v) < 1.0e20f) { if(v < featMin[column]) featMin[column] = v; if(v > featMax[column]) featMax[column] = v; featSum[column] += v; featSumSq[column] += (double)v * v; ++featFinite[column]; }
				}
			}
		}
		unsigned uniqueFlags = 0;
		for(int value = 0; value < 256; ++value) if(flagCounts[value]) ++uniqueFlags;
		_MESSAGE("MISL physics baseline: FLAG has %u distinct byte values across %llu samples", uniqueFlags, (unsigned long long)samples);
		for(int value = 0; value < 256; ++value) if(flagCounts[value]) _MESSAGE("MISL FLAG value 0x%02X: %llu samples", value, (unsigned long long)flagCounts[value]);
		for(int bit = 0; bit < 8; ++bit) _MESSAGE("MISL FLAG bit %d: set in %llu samples", bit, (unsigned long long)flagBits[bit]);
		if(yawFinite) {
			const double mean = yawSum / (double)yawFinite;
			const double variance = yawSumSq / (double)yawFinite - mean * mean;
			g_yawStdDev = (float)sqrt(variance > 1.0e-8 ? variance : 1.0e-8);
			_MESSAGE("MISL YAWR raw float profile: finite=%llu invalid=%llu min=%.6f max=%.6f mean=%.6f sd=%.6f (units not assumed)", (unsigned long long)yawFinite, (unsigned long long)yawInvalid, yawMin, yawMax, mean, g_yawStdDev);
		}
		else _MESSAGE("MISL YAWR raw float profile: no finite values (%llu invalid)", (unsigned long long)yawInvalid);
		for(int column = 0; column < 27; ++column)
			if(featFinite[column]) {
				const double mean = featSum[column] / (double)featFinite[column];
				const double variance = featSumSq[column] / (double)featFinite[column] - mean * mean;
				g_featStdDev[column] = (float)sqrt(variance > 1.0e-8 ? variance : 1.0e-8);
				_MESSAGE("MISL FEAT[%02d] raw float profile: finite=%llu min=%.6f max=%.6f mean=%.6f sd=%.6f", column, (unsigned long long)featFinite[column], featMin[column], featMax[column], mean, g_featStdDev[column]);
			}
			else _MESSAGE("MISL FEAT[%02d] raw float profile: no finite values", column);
		return true;
	}

	bool ReadJsonArray2(const Json & object, const char * key, int * a, int * b)
	{
		if(!object.contains(key) || !object[key].is_array() || object[key].size() != 2) return false;
		*a = object[key][0].get<int>(); *b = object[key][1].get<int>();
		return *a >= 0 && *b > *a;
	}

	int DecodeQuat(const unsigned char * p, float * q)
	{
		for(int i = 0; i < 4; ++i)
		{
			const int16_t v = (int16_t)((uint16_t)p[i * 2] | ((uint16_t)p[i * 2 + 1] << 8));
			q[i] = (float)v / 32767.0f;
		}
		float n = sqrtf(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
		if(!(n > 0.5f && n < 1.5f)) return 0;
		for(int i = 0; i < 4; ++i) q[i] /= n;
		return 1;
	}

	bool DecodeClipSignals(HANDLE file, const Json & clip, const Section * sigSection, unsigned sourceFrameOffset, unsigned frameCount, MotionClip * out)
	{
		if(!sigSection || !sigSection->length || !clip.contains("signal_range") || !clip["signal_range"].is_array() || clip["signal_range"].size() != 2) return true;
		try
		{
			const uint64_t offset = clip["signal_range"][0].get<uint64_t>();
			const uint64_t length = clip["signal_range"][1].get<uint64_t>();
			if(!length || offset > sigSection->length || length > sigSection->length - offset || length > 4ULL * 1024ULL * 1024ULL) return true;
			std::vector<char> bytes((size_t)length);
			if(!ReadAt(file, sigSection->offset + offset, bytes.data(), (DWORD)length)) return true;
			const Json signals = Json::parse(bytes.begin(), bytes.end());
			if(signals.contains("draw_curves") && signals["draw_curves"].is_object() &&
				signals["draw_curves"].contains("phase") && signals["draw_curves"]["phase"].is_array() &&
				signals["draw_curves"]["phase"].size() >= (size_t)sourceFrameOffset + frameCount)
			{
				out->gaitPhase.reserve(frameCount);
				for(unsigned i = 0; i < frameCount; ++i) {
					const Json & value = signals["draw_curves"]["phase"][sourceFrameOffset + i];
					out->gaitPhase.push_back(value.is_number() ? value.get<float>() : 0.0f);
				}
			}
			if(signals.contains("contacts") && signals["contacts"].is_array() &&
				signals["contacts"].size() >= (size_t)sourceFrameOffset + frameCount)
			{
				out->contactLeft.reserve(frameCount); out->contactRight.reserve(frameCount);
				for(unsigned i = 0; i < frameCount; ++i)
				{
					const Json & pair = signals["contacts"][sourceFrameOffset + i];
					if(!pair.is_array() || pair.size() < 2) { out->contactLeft.clear(); out->contactRight.clear(); break; }
					out->contactLeft.push_back(pair[0].is_number() ? pair[0].get<float>() : 0.0f);
					out->contactRight.push_back(pair[1].is_number() ? pair[1].get<float>() : 0.0f);
				}
			}
		}
		catch(...) { out->gaitPhase.clear(); out->contactLeft.clear(); out->contactRight.clear(); }
		return true;
	}

	float SampleSignal(const std::vector<float> & values, float frame)
	{
		if(values.empty()) return 0.0f;
		if(frame <= 0.0f) return values.front();
		const unsigned a = (unsigned)frame;
		if(a + 1 >= values.size()) return values.back();
		const float t = frame - (float)a;
		return values[a] + (values[a + 1] - values[a]) * t;
	}

	bool DecodePhysicsSamples(HANDLE file, uint64_t firstFrame, unsigned frameCount, MotionClip * out)
	{
		if(!g_physicsSectionsReady || !frameCount || !out) return false;
		if(firstFrame > g_flagSection.length || frameCount > g_flagSection.length - firstFrame ||
			firstFrame > g_yawSection.length / 4 || frameCount > g_yawSection.length / 4 - firstFrame ||
			firstFrame > g_featSection.length / 108 || frameCount > g_featSection.length / 108 - firstFrame) return false;
		try {
			out->flags.resize(frameCount); out->yawSignal.resize(frameCount); out->features.resize((size_t)frameCount * 27);
		} catch(...) { out->flags.clear(); out->yawSignal.clear(); out->features.clear(); return false; }
		std::vector<unsigned char> yawBytes, featBytes;
		try { yawBytes.resize((size_t)frameCount * 4); featBytes.resize((size_t)frameCount * 108); }
		catch(...) { out->flags.clear(); out->yawSignal.clear(); out->features.clear(); return false; }
		if(!ReadAt(file, g_flagSection.offset + firstFrame, out->flags.data(), frameCount) ||
			!ReadAt(file, g_yawSection.offset + firstFrame * 4, yawBytes.data(), (DWORD)yawBytes.size()) ||
			!ReadAt(file, g_featSection.offset + firstFrame * 108, featBytes.data(), (DWORD)featBytes.size())) {
			out->flags.clear(); out->yawSignal.clear(); out->features.clear(); return false;
		}
		for(unsigned i = 0; i < frameCount; ++i) {
			float y = 0.0f; memcpy(&y, yawBytes.data() + (size_t)i * 4, 4);
			out->yawSignal[i] = (y == y && fabsf(y) < 1.0e20f) ? y : 0.0f;
			for(int c = 0; c < 27; ++c) {
				float v = 0.0f; memcpy(&v, featBytes.data() + ((size_t)i * 27 + c) * 4, 4);
				out->features[(size_t)i * 27 + c] = (v == v && fabsf(v) < 1.0e20f) ? v : 0.0f;
			}
		}
		return true;
	}

	float LoopFrameAt(const MotionClip & clip, DWORD start, float speed, const MislMotionClipRange & trim, float offset)
	{
		const float maxFrame = (float)(clip.frameCount - 1);
		const float first = trim.enabled ? maxFrame * trim.startPercent / 100.0f : 0.0f;
		const float last = trim.enabled ? maxFrame * trim.endPercent / 100.0f : maxFrame;
		const float span = last - first;
		if(span < 1.0f || clip.sampleRate <= 0.0f || speed <= 0.0f) return first;
		float frame = first + (float)(GetTickCount() - start) * 0.001f * clip.sampleRate * speed + offset;
		frame = first + fmodf(frame - first, span);
		if(frame < first) frame += span;
		return frame;
	}

	float PhaseDistance(float a, float b)
	{
		float d = fabsf(a - b);
		while(d > 2.0f) d -= 2.0f;
		return d;
	}

	float FindAlignedLoopOffset(const MotionClip & from, const MotionClip & to, DWORD start, float speed,
		const MislMotionClipRange & trim, float currentOffset)
	{
		if(from.frameCount < 2 || to.frameCount < 2) return 0.0f;
		const float fromMax = (float)(from.frameCount - 1);
		const float fromFirst = trim.enabled ? fromMax * trim.startPercent / 100.0f : 0.0f;
		const float fromSpan = (trim.enabled ? fromMax * trim.endPercent / 100.0f : fromMax) - fromFirst;
		const float toMax = (float)(to.frameCount - 1);
		if(fromSpan < 1.0f || toMax < 1.0f) return 0.0f;
		const float toFirst = trim.enabled ? toMax * trim.startPercent / 100.0f : 0.0f;
		const float toSpan = (trim.enabled ? toMax * trim.endPercent / 100.0f : toMax) - toFirst;
		if(toSpan < 1.0f) return 0.0f;
		const float oldFrame = LoopFrameAt(from, start, speed, trim, currentOffset);
		const float oldPhase = SampleSignal(from.gaitPhase, oldFrame);
		const float oldLeft = SampleSignal(from.contactLeft, oldFrame);
		const float oldRight = SampleSignal(from.contactRight, oldFrame);
		const bool hasSignals = from.gaitPhase.size() == from.frameCount && to.gaitPhase.size() == to.frameCount;
		const bool hasContacts = from.contactLeft.size() == from.frameCount && from.contactRight.size() == from.frameCount &&
			to.contactLeft.size() == to.frameCount && to.contactRight.size() == to.frameCount;
		const bool hasFlags = from.flags.size() == from.frameCount && to.flags.size() == to.frameCount;
		const bool hasYaw = from.yawSignal.size() == from.frameCount && to.yawSignal.size() == to.frameCount;
		const bool hasFeatures = from.features.size() == (size_t)from.frameCount * 27 && to.features.size() == (size_t)to.frameCount * 27;
		const unsigned oldNearest = (unsigned)(oldFrame + 0.5f) < from.frameCount ? (unsigned)(oldFrame + 0.5f) : from.frameCount - 1;
		const float temporalFraction = (oldFrame - fromFirst) / fromSpan;
		float bestFrame = toFirst + temporalFraction * toSpan;
		if(hasSignals)
		{
			float bestScore = 1.0e30f;
			for(unsigned i = 0; i < to.frameCount; ++i)
			{
				float score = PhaseDistance(oldPhase, to.gaitPhase[i]);
				if(hasContacts) score += (fabsf(oldLeft - to.contactLeft[i]) + fabsf(oldRight - to.contactRight[i])) * 1.5f;
				// Conservative first use of opaque MISL data: preserve categorical/event
				// continuity and rank frames by standardized YAWR/FEAT similarity.
				// These signals never rotate or translate the live actor.
				if(hasFlags && from.flags[oldNearest] != to.flags[i]) score += 0.10f;
				if(hasYaw) score += 0.04f * fminf(3.0f, fabsf(from.yawSignal[oldNearest] - to.yawSignal[i]) / fmaxf(g_yawStdDev, 0.001f));
				if(hasFeatures) {
					float featureDistance = 0.0f;
					for(int c = 0; c < 27; ++c) {
						const float a = from.features[(size_t)oldNearest * 27 + c];
						const float b = to.features[(size_t)i * 27 + c];
						featureDistance += fminf(3.0f, fabsf(a - b) / fmaxf(g_featStdDev[c], 0.001f));
					}
					score += 0.04f * featureDistance / 27.0f;
				}
				// Prefer the nearest matching moment when the source phase is repeated.
				score += fabsf((float)i - (toFirst + temporalFraction * toSpan)) / toMax * 0.05f;
				if(score < bestScore) { bestScore = score; bestFrame = (float)i; }
			}
		}
		return bestFrame - toFirst;
	}

	float ComYawDegrees(const float * pose)
	{
		const float * q = pose + 4 * kFloatsPerBone + 3;
		return atan2f(2.0f * (q[3] * q[2] + q[0] * q[1]), 1.0f - 2.0f * (q[1] * q[1] + q[2] * q[2])) * 57.2957795f;
	}

	void LogSourceComYaw(int direction)
	{
		if(direction < 0 || direction >= kDirs) return;
		static int lastGait = -1, lastKind = -1, lastDirection = -1;
		if(g_activeGait != lastGait || g_activeKind != lastKind || direction != lastDirection)
		{
			float fx = 0.0f, fy = 0.0f;
			const bool haveRoot = SceneHooksRootForward(&fx, &fy);
			const float rootYaw = haveRoot ? atan2f(fx, fy) * 57.2957795f : 0.0f;
			const MotionClip & clip = g_clips[g_activeGait][g_activeKind][direction];
			_MESSAGE("MISL orientation probe (source only; root transform untouched): gait=%d kind=%d dir=%d clip=%s sourceCOMyaw=%.2f liveRootYaw=%s%.2f",
				g_activeGait, g_activeKind, direction, clip.id.c_str(), ComYawDegrees(g_pose), haveRoot ? "" : "unavailable/", rootYaw);
			lastGait = g_activeGait; lastKind = g_activeKind; lastDirection = direction;
		}
	}

	const char * DirToken(int dir)
	{
		static const char * tokens[kDirs] = { "f", "fl", "fr", "b", "bl", "br", "ll", "rr" };
		return (dir >= 0 && dir < kDirs) ? tokens[dir] : "f";
	}

	bool DecodeClip(HANDLE file, const Json & clip, const Json & skeletonBones,
		const std::vector<int> & canonicalSource, const std::vector<int> & outputIndices,
		const std::vector<int> & outputPos, const std::vector<int> & auxPos,
		const Section & auxSection, const Section & outqSection, const Section & outtSection, const Section * sigSection,
		const char * id, bool loop, MotionClip * out)
	{
		int start = 0, end = 0;
		int clipStart = 0, clipEnd = 0;
		if(!ReadJsonArray2(clip, "frame_range", &clipStart, &clipEnd)) return false;
		// The Editor preview and playback_duration cover frame_range. loop_range is
		// only a subrange marker; using it here shortened several authored cycles.
		start = clipStart; end = clipEnd;

		if(start < clipStart || end > clipEnd || end - start < 2) return false;
		const double duration = clip.value("playback_duration", 0.0);
		if(!(duration > 0.0)) return false;
		const float rate = (float)(clipEnd - clipStart - 1) / (float)duration;
		if(!(rate >= 1.0f && rate <= 120.0f)) return false;

		const size_t frameCount = (size_t)(end - start);
		std::vector<float> poses;
		try { poses.resize(frameCount * kBones * kFloatsPerBone); }
		catch(...) { return false; }
		unsigned char aux[904], outq[104], outt[156];
		for(size_t f = 0; f < frameCount; ++f)
		{
			const uint64_t sample = (uint64_t)start + f;
			if(!ReadAt(file, auxSection.offset + sample * 904, aux, sizeof(aux)) ||
				!ReadAt(file, outqSection.offset + sample * 104, outq, sizeof(outq)) ||
				!ReadAt(file, outtSection.offset + sample * 156, outt, sizeof(outt))) return false;
			for(int bone = 0; bone < kBones; ++bone)
			{
				const int src = canonicalSource[bone];
				if(src < 0 || (size_t)src >= skeletonBones.size()) return false;
				const int oq = outputPos[src];
				const int aq = auxPos[src];
				if(oq < 0 && aq < 0) return false;
				float * t = &poses[(f * kBones + bone) * kFloatsPerBone];
				if(oq >= 0)
				{
					const size_t p = (size_t)oq * 12;
					memcpy(t, outt + p, 12);
					if(!DecodeQuat(outq + (size_t)oq * 8, t + 3)) return false;
				}
			else
			{
				const Json & pos = skeletonBones[(size_t)src]["position"];
				if(!pos.is_array() || pos.size() != 3 || !DecodeQuat(aux + (size_t)aq * 8, t + 3)) return false;
				t[0] = pos[0].get<float>(); t[1] = pos[1].get<float>(); t[2] = pos[2].get<float>();
			}
			const Json & scale = skeletonBones[(size_t)src]["scale"];
			if(!scale.is_array() || scale.size() != 3) return false;
			t[7] = scale[0].get<float>(); t[8] = scale[1].get<float>(); t[9] = scale[2].get<float>();
		}
		}
		out->id = id; out->poses.swap(poses); out->frameCount = (unsigned)frameCount; out->sampleRate = rate; out->loop = loop;
		DecodeClipSignals(file, clip, sigSection, (unsigned)(start - clipStart), out->frameCount, out);
		if(!DecodePhysicsSamples(file, (uint64_t)start, out->frameCount, out))
			_MESSAGE("MISL features: opaque FLAG/YAWR/FEAT unavailable for clip=%s; phase/contact matching remains active", id);
		return true;
	}

	const Json * FindClip(const Json & clips, const std::string & id)
	{
		for(size_t i = 0; i < clips.size(); ++i)
			if(clips[i].is_object() && clips[i].value("id", std::string()) == id) return &clips[i];
		return NULL;
	}

	bool LoadOne(HANDLE file, const Json & catalog, const Json & bones, const std::vector<int> & canonicalSource,
		const std::vector<int> & outputIndices, const std::vector<int> & outputPos, const std::vector<int> & auxPos,
		const Section & aux, const Section & outq, const Section & outt, const Section * sigs, int gait, int kind, int dir)
	{
		const char * gaitName = gait == 0 ? "walk" : (gait == 1 ? "run" : "sprint");
		const char * roleName = kind == kStart ? "start" : (kind == kLoop ? "loop" : "stop");
		std::string id = std::string("gasp_neutral_") + gaitName + "_" + roleName + "_" + DirToken(dir);
		if(kind != kLoop) id += "_lfoot";
		const Json * found = FindClip(catalog["clips"], id);
		if(!found && kind != kLoop && dir == kLeft) { id = std::string("gasp_neutral_") + gaitName + "_" + roleName + "_lr_lfoot"; found = FindClip(catalog["clips"], id); }
		if(!found && kind != kLoop && dir == kRight) { id = std::string("gasp_neutral_") + gaitName + "_" + roleName + "_rl_lfoot"; found = FindClip(catalog["clips"], id); }
		if(!found) return false;
		return DecodeClip(file, *found, bones, canonicalSource, outputIndices, outputPos, auxPos,
			aux, outq, outt, sigs, id.c_str(), kind == kLoop, &g_clips[gait][kind][dir]);
	}

	bool LoadTransition(HANDLE file, const Json & catalog, const Json & bones, const std::vector<int> & canonicalSource,
		const std::vector<int> & outputIndices, const std::vector<int> & outputPos, const std::vector<int> & auxPos,
		const Section & aux, const Section & outq, const Section & outt, const Section * sigs, const char * id, MotionClip * out)
	{
		const Json * found = FindClip(catalog["clips"], id);
		if(!found) return false;
		return DecodeClip(file, *found, bones, canonicalSource, outputIndices, outputPos, auxPos,
			aux, outq, outt, sigs, id, false, out);
	}

	void LockSettings() { while(InterlockedExchange(&g_settingsLock, 1)) Sleep(0); }
	void UnlockSettings() { InterlockedExchange(&g_settingsLock, 0); }
	bool IsRegularFile(const char * path)
	{
		const DWORD attributes=GetFileAttributesA(path);
		return attributes!=INVALID_FILE_ATTRIBUTES && (attributes&FILE_ATTRIBUTE_DIRECTORY)==0;
	}
	bool BuildGameIniPath(char * out,size_t capacity)
	{
		char exePath[MAX_PATH]={0};
		const DWORD length=GetModuleFileNameA(NULL,exePath,MAX_PATH);
		if(!length || length>=MAX_PATH) return false;
		char * slash=strrchr(exePath,'\\');
		if(!slash) return false;
		*slash=0;
		return _snprintf_s(out,capacity,_TRUNCATE,"%s\\Data\\SKSE\\Plugins\\MISLMotionLE.ini",exePath)>=0;
	}
	bool BuildDocumentsIniPath(char * out,size_t capacity)
	{
		char docs[MAX_PATH]={0};
		if(SHGetFolderPathA(NULL,CSIDL_MYDOCUMENTS,NULL,SHGFP_TYPE_CURRENT,docs)!=S_OK) return false;
		return _snprintf_s(out,capacity,_TRUNCATE,"%s\\My Games\\Skyrim\\SKSE\\MISLMotionLE.ini",docs)>=0;
	}
	void SetDefaults()
	{
		for(int g = 0; g < kMislGroupCount; ++g) {
			g_settings.enabled[g] = true;
			for(int p = 0; p < kMislPhaseCount; ++p) {
				g_settings.speed[g][p] = 1.0f;
				g_settings.clipRange[g][p].enabled = false;
				g_settings.clipRange[g][p].startPercent = 0.0f;
				g_settings.clipRange[g][p].endPercent = 100.0f;
			}
		}
		g_settings.directionSmooth = 0.0f;
		g_settings.tudmAltHandoff = true;
		g_settings.tudmHandoffSeconds = 0.85f;
		g_settings.baseGaitWalk = false;
		InterlockedExchange(&g_settingsInitialized, 1);
	}
	void LoadSettings(const char * path)
	{
		LockSettings();
		SetDefaults();
		char gameIni[MAX_PATH]={0},documentsIni[MAX_PATH]={0};
		const bool hasGamePath=BuildGameIniPath(gameIni,sizeof(gameIni));
		const bool hasDocumentsPath=BuildDocumentsIniPath(documentsIni,sizeof(documentsIni));
		// The packaged Data INI is the canonical profile config. Keep an existing
		// Documents INI as a migration fallback for profiles without the packaged file.
		if(hasGamePath && (IsRegularFile(gameIni) || !hasDocumentsPath || !IsRegularFile(documentsIni)))
			strcpy_s(g_settingsPath,gameIni);
		else if(hasDocumentsPath)
			strcpy_s(g_settingsPath,documentsIni);
		const char * groups[kMislGroupCount] = { "Idle", "Walk", "Run", "Sprint" };
		const char * phases[kMislPhaseCount] = { "Start", "Loop", "Stop", "Transition" };
		for(int g = 0; g < kMislGroupCount; ++g) {
			g_settings.enabled[g] = GetPrivateProfileIntA(groups[g], "Enabled", g_settings.enabled[g] ? 1 : 0, g_settingsPath) != 0;
			for(int p = 0; p < kMislPhaseCount; ++p) {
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
				if(range.startPercent < 0.0f) range.startPercent = 0.0f; if(range.startPercent > 95.0f) range.startPercent = 95.0f;
				if(range.endPercent < range.startPercent + 5.0f) range.endPercent = range.startPercent + 5.0f;
				if(range.endPercent > 100.0f) range.endPercent = 100.0f;
			}
		}
		g_settings.directionSmooth = (float)GetPrivateProfileIntA("Direction", "SmoothMs", 0, g_settingsPath) / 1000.0f;
		g_settings.baseGaitWalk = GetPrivateProfileIntA("Controls", "BaseGaitWalk", 0, g_settingsPath) != 0;
		g_settings.tudmAltHandoff = GetPrivateProfileIntA("Compatibility", "TUDMAltHandoff", 1, g_settingsPath) != 0;
		g_settings.tudmHandoffSeconds = (float)GetPrivateProfileIntA("Compatibility", "TUDMAltHandoffMs", 850, g_settingsPath) / 1000.0f;
		if(g_settings.tudmHandoffSeconds < 0.25f) g_settings.tudmHandoffSeconds = 0.25f;
		if(g_settings.tudmHandoffSeconds > 2.0f) g_settings.tudmHandoffSeconds = 2.0f;
		if(!IsRegularFile(g_settingsPath))
			_MESSAGE("settings: INI not found; using built-in defaults (expected in Data\\SKSE\\Plugins and written after the first menu change): %s",g_settingsPath);
		else
			_MESSAGE("settings: loaded existing INI: %s",g_settingsPath);
		_MESSAGE("settings: loop multipliers Walk=%.2fx Run=%.2fx Sprint=%.2fx",g_settings.speed[kMislWalk][kMislLoop],g_settings.speed[kMislRun][kMislLoop],g_settings.speed[kMislSprint][kMislLoop]);
		(void)path;
		UnlockSettings();
	}
	void SaveSettings()
	{
		if(!g_settingsPath[0]) return;
		const char * groups[kMislGroupCount] = { "Idle", "Walk", "Run", "Sprint" };
		const char * phases[kMislPhaseCount] = { "Start", "Loop", "Stop", "Transition" };
		char value[32], key[64];
		for(int g = 0; g < kMislGroupCount; ++g) {
			WritePrivateProfileStringA(groups[g], "Enabled", g_settings.enabled[g] ? "1" : "0", g_settingsPath);
			for(int p = 0; p < kMislPhaseCount; ++p) {
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sSpeed", phases[p]); _snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.speed[g][p] * 100.0f + 0.5f)); WritePrivateProfileStringA(groups[g], key, value, g_settingsPath);
				const MislMotionClipRange & range = g_settings.clipRange[g][p];
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimEnabled", phases[p]); WritePrivateProfileStringA(groups[g], key, range.enabled ? "1" : "0", g_settingsPath);
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimStartPct", phases[p]); _snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(range.startPercent + 0.5f)); WritePrivateProfileStringA(groups[g], key, value, g_settingsPath);
				_snprintf_s(key, sizeof(key), _TRUNCATE, "%sTrimEndPct", phases[p]); _snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(range.endPercent + 0.5f)); WritePrivateProfileStringA(groups[g], key, value, g_settingsPath);
			}
		}
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.directionSmooth * 1000.0f + 0.5f)); WritePrivateProfileStringA("Direction", "SmoothMs", value, g_settingsPath);
		WritePrivateProfileStringA("Controls", "BaseGaitWalk", g_settings.baseGaitWalk ? "1" : "0", g_settingsPath);
		WritePrivateProfileStringA("Compatibility", "TUDMAltHandoff", g_settings.tudmAltHandoff ? "1" : "0", g_settingsPath);
		_snprintf_s(value, sizeof(value), _TRUNCATE, "%d", (int)(g_settings.tudmHandoffSeconds * 1000.0f + 0.5f)); WritePrivateProfileStringA("Compatibility", "TUDMAltHandoffMs", value, g_settingsPath);
	}
	bool Sample(const MotionClip & clip, DWORD start, float * pose, float speed, const MislMotionClipRange & trim)
	{
		if(!clip.frameCount || clip.poses.size() < (size_t)clip.frameCount * kBones * kFloatsPerBone) return false;
		const float maxFrame = (float)(clip.frameCount - 1);
		const float first = trim.enabled ? maxFrame * trim.startPercent / 100.0f : 0.0f;
		const float last = trim.enabled ? maxFrame * trim.endPercent / 100.0f : maxFrame;
		const float span = last - first;
		if(span < 1.0f) return false;
		float frame = first + (float)(GetTickCount() - start) * 0.001f * clip.sampleRate * speed + (clip.loop ? g_loopOffsetFrame : 0.0f);
		bool finished = false;
		if(clip.loop)
		{
			const DWORD elapsedMs = GetTickCount() - start;
			const float cycleSeconds = span / (clip.sampleRate * speed);
			const unsigned cycleIndex = cycleSeconds > 0.0f ? (unsigned)((elapsedMs * 0.001f) / cycleSeconds) : 0;
			if(start != g_lastLoopClockStart || clip.id != g_lastLoopClockClip) { g_lastLoopClockStart = start; g_lastLoopClockClip = clip.id; g_lastLoopClockIndex = 0xFFFFFFFFu; }
			if(cycleIndex != g_lastLoopClockIndex)
			{
				_MESSAGE("MISL loop clock: clip=%s cycle=%u elapsed=%.3fs expected=%.3fs rate=%.2fHz speed=%.2fx frames=%u",
					clip.id.c_str(), cycleIndex, elapsedMs * 0.001f, cycleSeconds, clip.sampleRate, speed, clip.frameCount);
				g_lastLoopClockIndex = cycleIndex;
			}
			frame = first + fmodf(frame - first, span);
		}
		else if(frame >= last) { frame = last; finished = true; }
		const unsigned a = (unsigned)frame;
		const unsigned b = (a + 1 < clip.frameCount) ? a + 1 : (clip.loop ? 0 : a);
		const float blend = frame - (float)a;
		const float * pa = clip.poses.data() + (size_t)a * kBones * kFloatsPerBone;
		const float * pb = clip.poses.data() + (size_t)b * kBones * kFloatsPerBone;
		for(int bone = 0; bone < kBones; ++bone)
		{
			const int at = bone * kFloatsPerBone;
			for(int k = 0; k < 3; ++k) pose[at + k] = pa[at + k] + (pb[at + k] - pa[at + k]) * blend;
			float dot = 0.0f;
			for(int k = 0; k < 4; ++k) dot += pa[at + 3 + k] * pb[at + 3 + k];
			const float sign = dot < 0.0f ? -1.0f : 1.0f;
			float norm = 0.0f;
			for(int k = 0; k < 4; ++k) { const float q = pa[at + 3 + k] + (sign * pb[at + 3 + k] - pa[at + 3 + k]) * blend; pose[at + 3 + k] = q; norm += q*q; }
			norm = sqrtf(norm); if(norm > 0.0001f) for(int k = 0; k < 4; ++k) pose[at + 3 + k] /= norm;
			for(int k = 7; k < 10; ++k) pose[at + k] = pa[at + k] + (pb[at + k] - pa[at + k]) * blend;
		}
		return !finished;
	}

	int GetDirection(UInt32 flags)
	{
		// Skyrim's actor flags can include a horizontal bit during a nominally
		// straight keyboard run (the test log shows W as 0xA6 = forward+right).
		// Prefer the actual pressed WASD keys for keyboard input; retain actor
		// movement flags as the gamepad/other-input fallback.
		const bool keyW=(GetAsyncKeyState('W')&0x8000)!=0, keyA=(GetAsyncKeyState('A')&0x8000)!=0;
		const bool keyS=(GetAsyncKeyState('S')&0x8000)!=0, keyD=(GetAsyncKeyState('D')&0x8000)!=0;
		if(keyW||keyA||keyS||keyD) {
			g_directionSource="WASD";
			int direction=-1;
			if(keyW&&!keyS) { if(keyA&&!keyD)direction=kForwardLeft; else if(keyD&&!keyA)direction=kForwardRight; else direction=kForward; }
			else if(keyS&&!keyW) { if(keyA&&!keyD)direction=kBackLeft; else if(keyD&&!keyA)direction=kBackRight; else direction=kBack; }
			else if(keyA&&!keyD) direction=kLeft;
			else if(keyD&&!keyA) direction=kRight;
			if(direction>=0) { g_keyboardLatchedDirection=direction; g_lastKeyboardSeen=GetTickCount(); g_keyboardSourceActive=true; }
			return direction;
		}
		const DWORD now=GetTickCount();
		if(g_keyboardSourceActive) {
			const DWORD age=now-g_lastKeyboardSeen;
			if(g_keyboardLatchedDirection>=0 && age<100) { g_directionSource="keyboard-latched"; return g_keyboardLatchedDirection; }
			if(age<350) { g_directionSource="keyboard-release"; return -1; }
			// Ignore actor flags for a short release window, even if they briefly
			// clear and reappear. If movement persists after that, treat it as a gamepad.
			g_keyboardSourceActive=false; g_keyboardLatchedDirection=-1;
		}
		g_directionSource="actor-flags";
		const bool f = (flags & Engine::kFlag1_MovingForward) != 0, b = (flags & Engine::kFlag1_MovingBack) != 0;
		const bool l = (flags & Engine::kFlag1_MovingLeft) != 0, r = (flags & Engine::kFlag1_MovingRight) != 0;
		if(f && !b && l && !r) return kForwardLeft;
		if(f && !b && r && !l) return kForwardRight;
		if(b && !f && l && !r) return kBackLeft;
		if(b && !f && r && !l) return kBackRight;
		if(f && !b) return kForward;
		if(b && !f) return kBack;
		if(l && !r) return kLeft; if(r && !l) return kRight;
		return -1;
	}

	int SmoothDirection(int target, bool enabled, float seconds, DWORD now)
	{
		static const int ring[8] = { kForward, kForwardRight, kRight, kBackRight, kBack, kBackLeft, kLeft, kForwardLeft };
		if(target < 0) { g_directionTarget = -1; g_directionInitialized = false; return target; }
		int targetStep = 0;
		for(int i = 0; i < 8; ++i) if(ring[i] == target) { targetStep = i; break; }
		const float targetAngle = (float)targetStep;
		if(!g_directionInitialized || !enabled || seconds <= 0.001f)
		{
			g_directionInitialized = true; g_directionTarget = target;
			g_smoothedDirection = g_directionFrom = g_directionTo = targetAngle;
			g_directionBlendDuration = 0.0f;
			g_directionStepBlendSeconds = seconds;
			return target;
		}
		if(target != g_directionTarget)
		{
			g_directionTarget = target;
			g_directionFrom = g_smoothedDirection;
			g_directionTo = targetAngle;
			float delta = g_directionTo - g_directionFrom;
			while(delta > 4.0f) { g_directionTo -= 8.0f; delta -= 8.0f; }
			while(delta < -4.0f) { g_directionTo += 8.0f; delta += 8.0f; }
			const int steps=(int)ceilf(fabsf(delta));
			g_directionStepBlendSeconds=seconds/(steps>0?steps:1);
			g_directionBlendStart = now;
			g_directionBlendDuration = seconds;
		}
		if(g_directionBlendDuration > 0.001f)
		{
			float t = (float)(now - g_directionBlendStart) / (g_directionBlendDuration * 1000.0f);
			if(t >= 1.0f) { t = 1.0f; g_directionBlendDuration = 0.0f; }
			if(t < 0.0f) t = 0.0f;
			const float eased = t * t * (3.0f - 2.0f * t);
			g_smoothedDirection = g_directionFrom + (g_directionTo - g_directionFrom) * eased;
		}
		float wrapped = fmodf(g_smoothedDirection, 8.0f);
		if(wrapped < 0.0f) wrapped += 8.0f;
		const int step = ((int)floorf(wrapped + 0.5f)) & 7;
		return ring[step];
	}

	bool Eligible(Actor * player, UInt32 flags)
	{
		if(!player) return false;
		if(flags & (Engine::kFlag1_Sneaking | Engine::kFlag1_Swimming)) return false;
		if(Engine::LifeState(player) != Engine::kLifeState_Alive || Engine::AttackState(player) != 0 ||
			Engine::WeaponState(player) == Engine::kWeaponState_Drawn || Engine::SitSleepState(player) != 0) return false;
		return !Engine::PlayerIsInMidair();
	}
}

bool MislMotionLoadGround(const char * path, char * error, size_t errorCapacity)
{
	LoadSettings(path);
	if(error && errorCapacity) error[0] = 0;
	if(!path) { ErrorText(error, errorCapacity, "invalid MISL path"); return false; }
	MislInspectReport report = {};
	char inspectError[512] = { 0 };
	if(!MislInspectFile(path, &report, inspectError, sizeof(inspectError))) { ErrorText(error, errorCapacity, inspectError); return false; }
	HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if(file == INVALID_HANDLE_VALUE) { ErrorText(error, errorCapacity, "could not reopen MISL file"); return false; }
	LARGE_INTEGER size;
	if(!GetFileSizeEx(file, &size)) { CloseHandle(file); ErrorText(error, errorCapacity, "could not read MISL size"); return false; }
	std::vector<Section> sections;
	if(!ReadSections(file, (uint64_t)size.QuadPart, &sections)) { CloseHandle(file); ErrorText(error, errorCapacity, "invalid MISL section directory"); return false; }
	const Section * metaSection = FindSection(sections, "META"), * aux = FindSection(sections, "AUXQ"), * outq = FindSection(sections, "OUTQ"), * outt = FindSection(sections, "OUTT");
	const Section * flag = FindSection(sections, "FLAG"), * yaw = FindSection(sections, "YAWR"), * feat = FindSection(sections, "FEAT");
	const Section * sigs = FindSection(sections, "SIGS");
	if(!metaSection || !aux || !outq || !outt || !flag || !yaw || !feat || metaSection->length > 96ULL * 1024ULL * 1024ULL)
		{ CloseHandle(file); ErrorText(error, errorCapacity, "MISL is missing META or pose sections"); return false; }
	std::vector<char> jsonBytes;
	try { jsonBytes.resize((size_t)metaSection->length); }
	catch(...) { CloseHandle(file); ErrorText(error, errorCapacity, "not enough memory for MISL catalog"); return false; }
	if(!ReadAt(file, metaSection->offset, jsonBytes.data(), (DWORD)metaSection->length))
		{ CloseHandle(file); ErrorText(error, errorCapacity, "could not read MISL catalog"); return false; }
	g_physicsSectionsReady = ProfilePhysicsSections(file, *flag, *yaw, *feat, report.sampleCount);
	if(g_physicsSectionsReady) { g_flagSection = *flag; g_yawSection = *yaw; g_featSection = *feat; }
	else _MESSAGE("MISL physics baseline: could not profile FLAG/YAWR/FEAT; pose loading will continue without feature ranking");

	unsigned loaded = 0, loadedLoops = 0, loadedSprintLoops = 0, loadedTransitions = 0;
	try
	{
		const Json catalog = Json::parse(jsonBytes.begin(), jsonBytes.end());
		if(!catalog.contains("skeleton") || !catalog["skeleton"].contains("bones") || !catalog["clips"].is_array())
			throw std::runtime_error("catalog skeleton or clips array missing");
		const Json & bones = catalog["skeleton"]["bones"];
		const std::vector<int> outputIndices = catalog["skeleton"]["output_indices"].get<std::vector<int> >();
		if(bones.size() != 126 || outputIndices.size() != 13) throw std::runtime_error("unsupported MISL skeleton layout");
		std::vector<int> outputPos(bones.size(), -1), auxPos(bones.size(), -1), canonicalSource(kBones, -1);
		for(size_t i = 0; i < outputIndices.size(); ++i) if(outputIndices[i] >= 0 && (size_t)outputIndices[i] < bones.size()) outputPos[(size_t)outputIndices[i]] = (int)i;
		int auxIndex = 0;
		for(size_t i = 0; i < bones.size(); ++i) if(outputPos[i] < 0) auxPos[i] = auxIndex++;
		if(auxIndex != 113) throw std::runtime_error("unsupported MISL auxiliary quaternion layout");
		std::vector<char> sourceUsed(bones.size(), 0);
		const size_t canonicalCount = fc::canonicalBoneNames.size();
		for(size_t b = 0; b < canonicalCount; ++b)
			for(size_t src = 0; src < bones.size(); ++src)
				if(!sourceUsed[src] && bones[src].value("name", std::string()) == fc::canonicalBoneNames[b]) { canonicalSource[b] = (int)src; sourceUsed[src] = 1; break; }
		for(size_t src = 0, outBone = canonicalCount; src < bones.size() && outBone < (size_t)kBones; ++src)
			if(!sourceUsed[src]) { canonicalSource[outBone++] = (int)src; sourceUsed[src] = 1; }
		for(int b = 0; b < kBones; ++b) if(canonicalSource[b] < 0) throw std::runtime_error("could not construct the complete MISL bone catalog");

		// Preserve the proven 99-bone LE ordering, then append every remaining
		// MISL node. Runtime binding is by name, so rigs may omit any node safely.
		std::vector<std::string> orderedBoneNames(kBones);
		std::vector<const char *> orderedBoneNamePtrs(kBones);
		std::vector<float> boneRest((size_t)kBones * kFloatsPerBone, 0.0f);
		for(int b = 0; b < kBones; ++b)
		{
			const int src = canonicalSource[b];
			orderedBoneNames[b] = bones[(size_t)src].value("name", std::string());
			if(orderedBoneNames[b].empty()) throw std::runtime_error("MISL skeleton contains an unnamed bone");
			orderedBoneNamePtrs[b] = orderedBoneNames[b].c_str();
			float * rest = &boneRest[(size_t)b * kFloatsPerBone];
			if((size_t)b < canonicalCount)
				memcpy(rest, fc::canonicalBoneRest[(size_t)b].data(), kFloatsPerBone * sizeof(float));
			else
			{
				const Json & position = bones[(size_t)src]["position"];
				const Json & scale = bones[(size_t)src]["scale"];
				if(!position.is_array() || position.size() != 3 || !scale.is_array() || scale.size() != 3)
					throw std::runtime_error("MISL auxiliary bone rest transform is invalid");
				for(int axis = 0; axis < 3; ++axis) { rest[axis] = position[axis].get<float>(); rest[7 + axis] = scale[axis].get<float>(); }
				rest[6] = 1.0f;
			}
		}
		if(!SceneHooksConfigureBoneCatalog(kBones, orderedBoneNamePtrs.data(), boneRest.data()))
			throw std::runtime_error("could not configure the complete MISL bone catalog in the pose engine");
		_MESSAGE("MISL skeleton: mapped %u catalog bones (99 known LE names plus %u additional MISL nodes)", kBones, kBones - (unsigned)canonicalCount);
		const uint64_t sampleCount = report.sampleCount;
		if(aux->length != sampleCount * 904 || outq->length != sampleCount * 104 || outt->length != sampleCount * 156)
			throw std::runtime_error("pose section widths changed");
		for(int gait = 0; gait < kGaits; ++gait)
			for(int dir = 0; dir < (gait == 2 ? 3 : kDirs); ++dir)
				for(int kind = 0; kind < kStop; ++kind) // stop clips stay unloaded until velocity-aware timing exists.
					if(LoadOne(file, catalog, bones, canonicalSource, outputIndices, outputPos, auxPos, *aux, *outq, *outt, sigs, gait, kind, dir))
					{
						++loaded;
						if(kind == kLoop) ++loadedLoops;
						if(gait == 2 && kind == kLoop) ++loadedSprintLoops;
					}
		if(loadedLoops < 16) throw std::runtime_error("not all 16 walk/run directional loops could be decoded");
		InterlockedExchange(&g_sprintClipsReady, loadedSprintLoops >= 3 ? 1 : 0);
		const char * transitionIds[kTransitionCount] = {
			"gasp_neutral_transition_run_to_sprint_lfoot",
			"gasp_neutral_transition_walk_to_sprint_lfoot",
			"gasp_neutral_transition_sprint_to_run_lfoot"
		};
		for(int t = 0; t < kTransitionCount; ++t)
			if(LoadTransition(file, catalog, bones, canonicalSource, outputIndices, outputPos, auxPos, *aux, *outq, *outt, sigs, transitionIds[t], &g_transitions[t])) ++loadedTransitions;
	}
	catch(const std::exception & e)
	{
		CloseHandle(file); ErrorText(error, errorCapacity, e.what()); return false;
	}
	catch(...)
	{
		CloseHandle(file); ErrorText(error, errorCapacity, "MISL ground clip decode failed"); return false;
	}
	CloseHandle(file);
	InterlockedExchange(&g_ready, 1);
	_MESSAGE("MISL ground: decoded %u walk/run/sprint start-loop clips (%u sprint loops), %u gait transitions; stops, jumps, vaults and environment data are not loaded", loaded, loadedSprintLoops, loadedTransitions);
	_MESSAGE("MISL coverage: Walk loop L=%s R=%s; Run loop L=%s R=%s",
		g_clips[0][kLoop][kLeft].frameCount?"loaded":"missing",g_clips[0][kLoop][kRight].frameCount?"loaded":"missing",
		g_clips[1][kLoop][kLeft].frameCount?"loaded":"missing",g_clips[1][kLoop][kRight].frameCount?"loaded":"missing");
	for(int gait=0;gait<kGaits;++gait) {
		const MotionClip & loop=g_clips[gait][kLoop][kForward];
		if(loop.frameCount && loop.sampleRate>0.0f)
			_MESSAGE("MISL timing: %s forward loop has %u frames at %.2f Hz (%.2f s per cycle at 1.00x; INI speed multiplier applies)",gait==0?"Walk":(gait==1?"Run":"Sprint"),loop.frameCount,loop.sampleRate,(float)(loop.frameCount-1)/loop.sampleRate);
	}
	return true;
}

void MislMotionTick()
{
	if(!InterlockedCompareExchange(&g_ready, 0, 0)) return;
	MislMotionSettings settings;
	LockSettings(); settings = g_settings; UnlockSettings();
	Actor * player = Engine::Player();
	const UInt32 flags = player ? Engine::ActorFlags1(player) : 0;
	const DWORD now = GetTickCount();
	const bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
	if(settings.tudmAltHandoff && altDown && !g_altWasDown) {
		g_tudmYieldUntil = now + (DWORD)(settings.tudmHandoffSeconds * 1000.0f);
		_MESSAGE("MISL handoff: Alt input detected; yielding pose for %u ms for TUDM dodge",(unsigned)(settings.tudmHandoffSeconds * 1000.0f));
	}
	g_altWasDown = altDown;
	const bool tudmYield = settings.tudmAltHandoff && g_tudmYieldUntil != 0 && (LONG)(g_tudmYieldUntil - now) > 0;
	if(g_tudmYieldUntil && !tudmYield) g_tudmYieldUntil = 0;
	SceneHooksSetExitBlend(tudmYield ? 0.06f : 0.22f);
	if(tudmYield)
	{
		LogInteropYield(true, "TUDM-Alt");
		SceneHooksSetPose(false, NULL, 0, 0.0f);
		g_phase = kPhaseIdle; g_activeGait = g_activeDir = g_activeKind = -1; g_activeTransition = -1;
		LogMotionDiagnostic(flags, true, false, false, "TUDM-Alt");
		return;
	}
	bool slideVariableFound = false;
	const bool freeRunSliding = FreeRunSlideState(player, &slideVariableFound);
	const bool eligible = Eligible(player, flags);
	if(freeRunSliding)
	{
		LogInteropYield(false, NULL);
		if(!g_wasFreeRunSliding) _MESSAGE("MISL handoff: FreeRun SkyParkourSliding is active; releasing MISL pose to the animation graph");
		g_wasFreeRunSliding = true;
		SceneHooksSetPose(false, NULL, 0, 0.0f);
		g_phase = kPhaseIdle; g_activeGait = g_activeDir = g_activeKind = -1; g_activeTransition = -1;
		LogMotionDiagnostic(flags, eligible, slideVariableFound, true, "FreeRun-slide");
		return;
	}
	if(g_wasFreeRunSliding)
	{
		_MESSAGE("MISL handoff: FreeRun slide ended; ground locomotion may resume");
		g_wasFreeRunSliding = false;
	}
	if(!eligible)
	{
		LogInteropYield(false, NULL);
		if(g_phase != kPhaseIdle) SceneHooksSetPose(false, NULL, 0, 0.0f);
		g_phase = kPhaseIdle; g_activeGait = g_activeDir = g_activeKind = -1; g_activeTransition = -1;
		LogMotionDiagnostic(flags, false, slideVariableFound, false);
		return;
	}
	const char * handoffReason = "none";
	if(YieldToOtherMovement(flags, &handoffReason))
	{
		LogInteropYield(true, handoffReason);
		if(g_phase != kPhaseIdle) SceneHooksSetPose(false, NULL, 0, 0.0f);
		g_phase = kPhaseIdle; g_activeGait = g_activeDir = g_activeKind = -1; g_activeTransition = -1;
		LogMotionDiagnostic(flags, true, slideVariableFound, false, handoffReason);
		return;
	}
	LogInteropYield(false, NULL);
	const int rawDirection = GetDirection(flags);
	// User's Skyrim LE control model: WASD is MISL Run (jog), Shift+WASD is
	// MISL Sprint. Do not select MISL Walk from Skyrim's Walking flag; that flag
	// is commonly set for ordinary movement and was causing the group swap.
	const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
	InterlockedExchange(&g_shiftHeld, shiftHeld ? 1 : 0);
	int group = shiftHeld ? kMislSprint : (settings.baseGaitWalk ? kMislWalk : kMislRun);
	int gait = shiftHeld ? 2 : (settings.baseGaitWalk ? 0 : 1);
	const bool smoothWithinLoop = rawDirection >= 0 && g_phase == kPhaseLoop && g_activeGait == gait && g_activeDir >= 0;
	const int direction = SmoothDirection(rawDirection, smoothWithinLoop, settings.directionSmooth, now);
	// This MISL currently has Sprint loops only for forward and forward diagonals.
	// For other Shift directions release to Skyrim's graph; never substitute Walk/Run
	// clips under a Sprint input, which looked like a gait blend to the player.
	if(gait == 2 && direction >= 0 && (direction > kForwardRight || !g_clips[2][kLoop][direction].frameCount)) {
		if(g_phase != kPhaseIdle) SceneHooksSetPose(false, NULL, 0, 0.12f);
		g_phase = kPhaseIdle; g_activeGait = g_activeDir = g_activeKind = -1; g_activeTransition = -1;
		LogMotionDiagnostic(flags, true, slideVariableFound, false, "sprint-direction-unavailable");
		return;
	}
	if(direction < 0 || !settings.enabled[group])
	{
		// The catalog stop clips last several seconds, but this prototype has no
		// measured actor velocity to synchronize them with. Playing them after
		// input reaches zero creates extra in-place steps, so release to the
		// engine animation graph with a short blend until velocity-aware stops exist.
		if(g_phase != kPhaseIdle) SceneHooksSetPose(false, NULL, 0, 0.18f);
		g_phase = kPhaseIdle; g_activeGait = g_activeDir = g_activeKind = -1; g_activeTransition = -1;
		LogMotionDiagnostic(flags, true, slideVariableFound, false);
		return;
	}
	if(g_phase == kPhaseStop)
	{
		// The player resumed input before the authored stop completed. Start a
		// fresh locomotion transition from the current engine pose.
		SceneHooksSetPose(false, NULL, 0, 0.10f);
		g_phase = kPhaseIdle; g_activeKind = -1;
	}
	if(g_phase == kPhaseIdle || g_activeGait != gait || g_activeDir != direction)
	{
		const int previousGait = g_activeGait;
		const bool gaitChanged = previousGait != gait;
		const bool directionOnly = !gaitChanged && g_phase == kPhaseLoop && g_activeDir >= 0 && g_activeDir != direction;
		int transition = -1;
		if(gaitChanged && direction == kForward) {
			if(previousGait == 1 && gait == 2) transition = kTransRunToSprint;
			else if(previousGait == 0 && gait == 2) transition = kTransWalkToSprint;
			else if(previousGait == 2 && (gait == 0 || gait == 1)) transition = kTransSprintToRun;
		}
		if(transition >= 0 && g_transitions[transition].frameCount) {
			g_phase = kPhaseTransition; g_activeTransition = transition; g_activeKind = kTransitionKind;
			g_loopOffsetFrame = 0.0f;
			g_phaseStart = now; ++g_poseKey;
			g_phaseBlend = 0.12f;
		} else {
		MotionClip & start = g_clips[gait][kStart][direction];
			const bool beginAuthoredStart = g_phase == kPhaseIdle || (gait == 2 && gaitChanged);
			if(directionOnly) {
				const MotionClip & oldLoop = g_clips[gait][kLoop][g_activeDir];
				const MotionClip & newLoop = g_clips[gait][kLoop][direction];
				g_loopOffsetFrame = FindAlignedLoopOffset(oldLoop, newLoop, g_phaseStart,
					settings.speed[group][kMislLoop], settings.clipRange[group][kMislLoop], g_loopOffsetFrame);
				g_phase = kPhaseLoop; g_activeKind = kLoop; g_phaseStart = now; ++g_poseKey; g_phaseBlend = g_directionStepBlendSeconds;
			}
			else if(beginAuthoredStart && start.frameCount) { g_loopOffsetFrame = 0.0f; g_phase = kPhaseStart; g_activeKind = kStart; g_phaseStart = now; ++g_poseKey; g_phaseBlend = 0.12f; }
			else { g_loopOffsetFrame = 0.0f; g_phase = kPhaseLoop; g_activeKind = kLoop; g_phaseStart = now; ++g_poseKey; g_phaseBlend = 0.12f; }
			g_activeTransition = -1;
		}
		g_activeGait = gait; g_activeDir = direction;
	}
	if(g_phase == kPhaseTransition)
	{
		MotionClip & transition = g_transitions[g_activeTransition];
		if(Sample(transition,g_phaseStart,g_pose,settings.speed[group][kMislTransition],settings.clipRange[group][kMislTransition])) {
			SceneHooksSetPose(true,g_pose,g_poseKey,0.12f);
			LogMotionDiagnostic(flags,true,slideVariableFound,false);
			return;
		}
		// Sample has populated the authored final frame. Apply it before switching
		// pose keys so the following loop crossfade starts from a pose seen in-game.
		SceneHooksSetPose(true,g_pose,g_poseKey,0.12f);
		g_phase = kPhaseLoop; g_activeKind = kLoop; g_activeTransition = -1; g_phaseStart = now; ++g_poseKey;
		g_phaseBlend = 0.12f;
		return;
	}
	if(g_phase == kPhaseStart)
	{
		MotionClip & start = g_clips[g_activeGait][kStart][g_activeDir];
		const bool startPlaying = Sample(start, g_phaseStart, g_pose, settings.speed[group][kMislStart], settings.clipRange[group][kMislStart]);
		LogSourceComYaw(g_activeDir);
		if(startPlaying) { SceneHooksSetPose(true, g_pose, g_poseKey, 0.12f); LogMotionDiagnostic(flags, true, slideVariableFound, false); return; }
		// Preserve the final authored start pose for one update before the loop.
		SceneHooksSetPose(true,g_pose,g_poseKey,0.12f);
		g_phase = kPhaseLoop; g_activeKind = kLoop; g_phaseStart = now; ++g_poseKey;
		g_phaseBlend = 0.12f;
		return;
	}
	MotionClip & loop = g_clips[g_activeGait][kLoop][g_activeDir];
	if(Sample(loop, g_phaseStart, g_pose, settings.speed[group][kMislLoop], settings.clipRange[group][kMislLoop])) {
		LogSourceComYaw(g_activeDir);
		SceneHooksSetPose(true, g_pose, g_poseKey, g_phaseBlend);
	}
	else SceneHooksSetPose(false, NULL, 0, 0.12f);
	LogMotionDiagnostic(flags, true, slideVariableFound, false);
}

void MislMotionGetSettings(MislMotionSettings * settings)
{
	if(!settings) return;
	if(!InterlockedCompareExchange(&g_settingsInitialized,0,0)) { LockSettings(); if(!g_settingsInitialized) SetDefaults(); UnlockSettings(); }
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
	if(first < 0.0f) first=0.0f; if(first > 95.0f) first=95.0f;
	if(last < first+5.0f) last=first+5.0f; if(last > 100.0f) last=100.0f;
	LockSettings(); MislMotionClipRange & r=g_settings.clipRange[group][phase]; r.enabled=enabled; r.startPercent=first; r.endPercent=last; UnlockSettings();
}

void MislMotionSetBaseGaitWalk(bool walk)
{
	LockSettings(); g_settings.baseGaitWalk=walk; UnlockSettings();
}

void MislMotionSetDirectionSmooth(float seconds)
{
	if(seconds < 0.0f) seconds = 0.0f; if(seconds > 1.5f) seconds = 1.5f;
	LockSettings(); g_settings.directionSmooth = seconds; UnlockSettings();
}

void MislMotionSaveSettings()
{
	LockSettings(); SaveSettings(); UnlockSettings();
}

void MislMotionGetRuntimeInfo(char * out, size_t capacity)
{
	if(!out || !capacity) return;
	if(g_tudmYieldUntil && (LONG)(g_tudmYieldUntil - GetTickCount()) > 0) {
		_snprintf_s(out, capacity, _TRUNCATE, "TUDM dodge / MISL yielded (Alt)\nPose cedida ao grafo do Skyrim");
		return;
	}
	if(!InterlockedCompareExchange(&g_ready, 0, 0)) {
		_snprintf_s(out, capacity, _TRUNCATE, "MISL a carregar\nA aguardar DataLoaded");
		return;
	}
	if(g_activeGait < 0 || g_activeGait >= kGaits || g_activeDir < 0 || g_activeDir >= kDirs || g_phase == kPhaseIdle) {
		_snprintf_s(out, capacity, _TRUNCATE, "Grafo de animacao do Skyrim\nSem clip MISL ativo");
		return;
	}
	const char * gaits[] = { "Walk", "Run", "Sprint" };
	const char * dirs[] = { "F", "FL", "FR", "B", "BL", "BR", "L", "R" };
	const char * clip = "-";
	const MotionClip * activeClip = NULL;
	int settingGroup = g_activeGait + 1;
	int settingPhase = g_activeKind;
	if(g_phase == kPhaseTransition && g_activeTransition >= 0 && g_activeTransition < kTransitionCount)
	{
		activeClip = &g_transitions[g_activeTransition];
		clip = activeClip->id.c_str();
		settingPhase = kMislTransition;
	}
	else if(g_activeKind >= 0 && g_activeKind < kKinds)
	{
		activeClip = &g_clips[g_activeGait][g_activeKind][g_activeDir];
		clip = activeClip->id.c_str();
	}
	MislMotionSettings settings;
	LockSettings(); settings = g_settings; UnlockSettings();
	if(activeClip && activeClip->frameCount > 1 && activeClip->sampleRate > 0.0f &&
		settingGroup >= 0 && settingGroup < kMislGroupCount && settingPhase >= 0 && settingPhase < kMislPhaseCount)
	{
		const MislMotionClipRange & trim = settings.clipRange[settingGroup][settingPhase];
		const float speed = settings.speed[settingGroup][settingPhase];
		const float fullDuration = (float)(activeClip->frameCount - 1) / activeClip->sampleRate;
		const float first = trim.enabled ? (activeClip->frameCount - 1) * trim.startPercent / 100.0f : 0.0f;
		const float last = trim.enabled ? (activeClip->frameCount - 1) * trim.endPercent / 100.0f : (float)(activeClip->frameCount - 1);
		const float selectedDuration = (last - first) / (activeClip->sampleRate * speed);
		const float effectiveDuration = selectedDuration;
		float elapsed = (float)(GetTickCount() - g_phaseStart) * 0.001f;
		if(activeClip->loop && effectiveDuration > 0.0f && activeClip->sampleRate > 0.0f && speed > 0.0f) {
			elapsed += g_loopOffsetFrame / (activeClip->sampleRate * speed);
			elapsed = fmodf(elapsed, effectiveDuration);
		}
		if(elapsed < 0.0f) elapsed = 0.0f;
		if(elapsed > effectiveDuration) elapsed = effectiveDuration;
		const int progress = effectiveDuration > 0.0f ? (int)(elapsed * 100.0f / effectiveDuration + 0.5f) : 0;
		_snprintf_s(out, capacity, _TRUNCATE, "%s / %s / %s\n%s\nBase %.2fs | atual %.2fs | %.2fx | Trim %s %.0f-%.0f%%\n%.2fs / %.2fs | %d%%",
			gaits[g_activeGait], PhaseName(g_phase), dirs[g_activeDir], clip, fullDuration, effectiveDuration, speed,
			trim.enabled ? "ON" : "OFF", trim.enabled ? trim.startPercent : 0.0f, trim.enabled ? trim.endPercent : 100.0f,
			elapsed, effectiveDuration, progress);
	}
	else
		_snprintf_s(out, capacity, _TRUNCATE, "%s / %s / %s\n%s", gaits[g_activeGait], PhaseName(g_phase), dirs[g_activeDir], clip);
}

void MislMotionGetClipName(int group, int phase, char * out, size_t capacity)
{
	if(!out || !capacity) return;
	if(!InterlockedCompareExchange(&g_ready, 0, 0)) { _snprintf_s(out, capacity, _TRUNCATE, "MISL a carregar"); return; }
	if(group < 1 || group > 3 || phase < 0 || phase >= kMislPhaseCount) {
		_snprintf_s(out, capacity, _TRUNCATE, "%s", group == kMislIdle ? "Idle / turn clips" : "Unavailable"); return;
	}
	const int gait = group - 1;
	const int direction = (g_activeGait == gait && g_activeDir >= 0 && g_activeDir < kDirs) ? g_activeDir : kForward;
	const MotionClip * clip = NULL;
	if(phase == kMislTransition) {
		if(g_phase == kPhaseTransition && g_activeTransition >= 0 && g_activeTransition < kTransitionCount) clip = &g_transitions[g_activeTransition];
		else clip = &g_transitions[kTransRunToSprint];
	} else if(phase >= 0 && phase < kKinds) clip = &g_clips[gait][phase][direction];
	if(clip && !clip->id.empty()) _snprintf_s(out, capacity, _TRUNCATE, "%s", clip->id.c_str());
	else _snprintf_s(out, capacity, _TRUNCATE, "Clip indisponivel");
}




