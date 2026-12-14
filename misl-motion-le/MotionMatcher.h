#pragma once

#include "MislDatabase.h"
#include "MotionPhysics.h"

struct MotionPhaseConfig
{
	float speedMult;
	bool trimEnabled;
	float trimStartPct;
	float trimEndPct;
};

struct MotionMatcherParams
{
	bool motionMatchingEnabled;
	bool speedMatchingEnabled;
	float searchHz;             // default 10.0 Hz
	float rateMin;              // default 0.85
	float rateMax;              // default 1.15
	bool groupEnabled[4];       // Idle, Walk, Run, Sprint
	MotionPhaseConfig phaseConfig[4][4]; // [group: Idle/Walk/Run/Sprint][phase: Start/Loop/Stop/Transition]
};

struct MotionMatchResult
{
	bool active;
	bool discontinuity;         // true if clip/frame jumped -> trigger inertialization
	int clipIndex;
	uint32_t frameA;
	uint32_t frameB;
	float alpha;
	float playbackRate;
	float matchScore;
	float queryMs;
	float contactL;
	float contactR;
};

class MotionMatcher
{
public:
	enum PhaseState
	{
		kPhaseNone = 0,
		kPhaseStart = 1,
		kPhaseLoop = 2,
		kPhaseTransition = 3,
		kPhaseStop = 4
	};

	MotionMatcher();
	void Reset();

	MotionMatchResult Tick(const MislDatabase & db, const MotionPhysicsState & physics,
		const MotionMatcherParams & params, float dt);

private:
	int m_curClip;
	float m_curFrame;           // relative to clip's localStart [0 .. frameCount-1]
	float m_searchTimer;
	PhaseState m_phase;
	MislGait m_activeGait;
	MislGait m_stopGait;
	MislGait m_lastGait;
	int m_lastDir8;
	bool m_clipFinished;
	float m_lastScore;
	float m_lastQueryMs;
	float m_trajUnitScale;      // auto-calibrated Skyrim units -> FEAT trajectory units
	bool m_unitScaleReady;

	void CalibrateUnits(const MislDatabase & db);
	int RunSearch(const MislDatabase & db, const MotionPhysicsState & physics,
		const MotionMatcherParams & params, uint32_t & outLocalSample, float & outScore, float & outMs) const;
};
