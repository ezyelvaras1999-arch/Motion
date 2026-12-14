#pragma once

#include "MislDatabase.h"
#include "MotionPhysics.h"

struct MotionMatcherParams
{
	bool motionMatchingEnabled;
	bool speedMatchingEnabled;
	float searchHz;             // default 10.0 Hz
	float rateMin;              // default 0.65
	float rateMax;              // default 1.45
	float userSpeedMult;        // from KHAOS menu (default 1.0)
	bool trimEnabled;
	float trimStartPct;
	float trimEndPct;
	bool groupEnabled[4];       // Idle, Walk, Run, Sprint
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
	MotionMatcher();
	void Reset();

	MotionMatchResult Tick(const MislDatabase & db, const MotionPhysicsState & physics,
		const MotionMatcherParams & params, float dt);

private:
	int m_curClip;
	float m_curFrame;           // relative to clip's localStart [0 .. frameCount-1]
	float m_searchTimer;
	MislGait m_lastGait;
	int m_lastDir8;
	float m_lastScore;
	float m_lastQueryMs;
	float m_trajUnitScale;      // auto-calibrated Skyrim units -> FEAT trajectory units
	bool m_unitScaleReady;

	void CalibrateUnits(const MislDatabase & db);
	int RunSearch(const MislDatabase & db, const MotionPhysicsState & physics,
		const MotionMatcherParams & params, uint32_t & outLocalSample, float & outScore, float & outMs) const;
};
