#include "MotionMatcher.h"

#include <windows.h>
#include <math.h>
#include <string.h>

namespace
{
	float ClampF(float v, float lo, float hi)
	{
		return v < lo ? lo : (v > hi ? hi : v);
	}

	int Dir8FromLocal(float x, float y)
	{
		if(x * x + y * y < 0.01f) return kDirF;
		const float ang = atan2f(x, y) * 57.2957795f; // -180..180, 0 = forward
		if(ang >= -22.5f && ang < 22.5f) return kDirF;
		if(ang >= 22.5f && ang < 67.5f) return kDirFR;
		if(ang >= 67.5f && ang < 112.5f) return kDirR;
		if(ang >= 112.5f && ang < 157.5f) return kDirBR;
		if(ang >= -67.5f && ang < -22.5f) return kDirFL;
		if(ang >= -112.5f && ang < -67.5f) return kDirL;
		if(ang >= -157.5f && ang < -112.5f) return kDirBL;
		return kDirB;
	}
}

MotionMatcher::MotionMatcher()
{
	Reset();
}

void MotionMatcher::Reset()
{
	m_curClip = -1;
	m_curFrame = 0.0f;
	m_searchTimer = 0.0f;
	m_lastGait = kGaitIdle;
	m_lastDir8 = kDirF;
	m_lastScore = 0.0f;
	m_lastQueryMs = 0.0f;
	m_trajUnitScale = 1.0f;
	m_unitScaleReady = false;
}

void MotionMatcher::CalibrateUnits(const MislDatabase & db)
{
	if(m_unitScaleReady || !db.HasFeatures()) return;
	const float * sc = db.FeatureScale();
	// In Skyrim units, 0.4s-0.6s trajectory displacement stddev is ~40..180 units.
	// In meters, it is ~0.5..2.5 meters.
	float maxPosScale = 0.0f;
	for(int i = 0; i < 6; ++i)
	{
		if(sc[i] > maxPosScale) maxPosScale = sc[i];
	}
	if(maxPosScale > 0.01f && maxPosScale < 5.0f)
		m_trajUnitScale = 1.0f / 69.99125f; // Skyrim units -> meters
	else if(maxPosScale > 5.0f && maxPosScale < 300.0f)
		m_trajUnitScale = 1.0f; // already Skyrim units / cm-like
	else
		m_trajUnitScale = 1.0f;
	m_unitScaleReady = true;
}

int MotionMatcher::RunSearch(const MislDatabase & db, const MotionPhysicsState & physics,
	const MotionMatcherParams & params, uint32_t & outLocalSample, float & outScore, float & outMs) const
{
	LARGE_INTEGER freq, t0, t1;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&t0);

	const float * mean = db.FeatureMean();
	const float * scale = db.FeatureScale();

	// Build normalized 27-float query vector matching MISL FEAT layout:
	// [0..5]:  3 future trajectory positions (posX_0, posY_0, posX_1, posY_1, posX_2, posY_2)
	// [6..11]: 3 future trajectory directions (dirX_0, dirY_0, dirX_1, dirY_1, dirX_2, dirY_2)
	// [12..26]: pose/velocity continuity from current sample (or 0 if none)
	float qNorm[MislDatabase::kFeatureDim];
	const float rawTraj[12] = {
		physics.trajectory[0].posX * m_trajUnitScale,
		physics.trajectory[0].posY * m_trajUnitScale,
		physics.trajectory[1].posX * m_trajUnitScale,
		physics.trajectory[1].posY * m_trajUnitScale,
		physics.trajectory[2].posX * m_trajUnitScale,
		physics.trajectory[2].posY * m_trajUnitScale,
		physics.trajectory[0].dirX,
		physics.trajectory[0].dirY,
		physics.trajectory[1].dirX,
		physics.trajectory[1].dirY,
		physics.trajectory[2].dirX,
		physics.trajectory[2].dirY
	};
	for(int idx = 0; idx < 12; ++idx)
	{
		qNorm[idx] = (rawTraj[idx] - mean[idx]) * scale[idx];
	}

	const float * curFeat = NULL;
	if(m_curClip >= 0)
	{
		const MislClipInfo * cc = db.GetClip((uint32_t)m_curClip);
		if(cc && cc->frameCount > 0)
		{
			uint32_t cf = (uint32_t)(m_curFrame + 0.5f);
			if(cf >= cc->frameCount) cf = cc->frameCount - 1;
			curFeat = db.NormalizedFeature(cc->localStart + cf);
		}
	}
	for(int k = 12; k < MislDatabase::kFeatureDim; ++k)
		qNorm[k] = curFeat ? curFeat[k] : 0.0f;

	const MislGait wantGait = physics.desiredGait;
	const int wantDir8 = physics.hasInput ? Dir8FromLocal(physics.desiredLocalDirX, physics.desiredLocalDirY) : kDirF;
	const float wTraj = 1.40f;
	const float wPose = curFeat ? 0.35f : 0.0f;

	float bestScore = 1.0e30f;
	int bestClip = -1;
	uint32_t bestSample = 0;

	const uint32_t clipCount = db.ClipCount();
	for(uint32_t ci = 0; ci < clipCount; ++ci)
	{
		const MislClipInfo * clip = db.GetClip(ci);
		if(!clip || !clip->searchable || clip->frameCount < 2) continue;

		// Gait filtering
		if(wantGait == kGaitSprint)
		{
			if(clip->gait != kGaitSprint && clip->gait != kGaitTransition) continue;
		}
		else if(wantGait == kGaitRun)
		{
			if(clip->gait != kGaitRun && clip->gait != kGaitTransition) continue;
		}
		else if(wantGait == kGaitWalk)
		{
			if(clip->gait != kGaitWalk) continue;
		}
		else
		{
			if(clip->gait != kGaitIdle && clip->kind != kKindStop && clip->kind != kKindTurn) continue;
		}

		// Clip quality & directional consistency bias
		float clipBias = 0.0f;
		if(clip->terrain != physics.terrain) clipBias += 0.40f;
		if(strstr(clip->id.c_str(), "relaxed") != NULL) clipBias += 0.30f;
		if(physics.speedXY > 130.0f && (clip->kind == kKindStart || clip->kind == kKindTransition))
			clipBias += 1.50f;
		if(physics.hasInput && clip->dir8 >= 0 && clip->dir8 != wantDir8)
		{
			int diff = abs(clip->dir8 - wantDir8);
			if(diff > 4) diff = 8 - diff;
			if(diff == 1) clipBias += 1.50f;
			else clipBias += 8.00f;
		}

		// Don't jump to the very last frame of a non-loop clip
		const uint32_t searchableFrames = clip->loop ? clip->frameCount : (clip->frameCount > 4 ? clip->frameCount - 4 : clip->frameCount);

		for(uint32_t f = 0; f < searchableFrames; ++f)
		{
			const uint32_t s = clip->localStart + f;
			const float * fn = db.NormalizedFeature(s);
			if(!fn) continue;

			float trajCost = 0.0f;
			for(int k = 0; k < 12; ++k)
			{
				const float d = qNorm[k] - fn[k];
				trajCost += d * d;
			}
			float poseCost = 0.0f;
			if(wPose > 0.0f)
			{
				for(int k = 12; k < 27; ++k)
				{
					const float d = qNorm[k] - fn[k];
					poseCost += d * d;
				}
			}

			float score = wTraj * trajCost + wPose * poseCost + clipBias;

			// Continuing-clip hysteresis to prevent erratic frame-to-frame switching
			if((int)ci == m_curClip)
			{
				score -= 0.45f;
				if(fabsf((float)f - m_curFrame) < 6.0f) score -= 0.65f;
			}

			if(score < bestScore)
			{
				bestScore = score;
				bestClip = (int)ci;
				bestSample = s;
			}
		}
	}

	QueryPerformanceCounter(&t1);
	outMs = (float)((double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart);
	outLocalSample = bestSample;
	outScore = bestScore;
	return bestClip;
}

MotionMatchResult MotionMatcher::Tick(const MislDatabase & db, const MotionPhysicsState & physics,
	const MotionMatcherParams & params, float dt)
{
	MotionMatchResult res = {};
	res.clipIndex = -1;

	if(!db.IsLoaded()) { Reset(); return res; }
	CalibrateUnits(db);

	const MislGait gait = physics.desiredGait;
	if(gait == kGaitIdle && !physics.hasInput && physics.speedXY < 15.0f)
	{
		// Release smoothly to Skyrim's native idle when standing still
		m_curClip = -1;
		m_curFrame = 0.0f;
		m_lastGait = kGaitIdle;
		return res;
	}

	const int groupIdx = (gait >= kGaitIdle && gait <= kGaitSprint) ? (int)gait : (int)kGaitRun;
	if(!params.groupEnabled[groupIdx])
	{
		m_curClip = -1;
		return res;
	}

	const bool gaitChanged = (gait != m_lastGait);
	m_lastGait = gait;

	bool needSearch = (m_curClip < 0) || gaitChanged;
	m_searchTimer += dt;
	const float searchInterval = params.searchHz > 0.5f ? (1.0f / params.searchHz) : 0.1f;
	if(m_searchTimer >= searchInterval)
	{
		m_searchTimer = 0.0f;
		needSearch = true;
	}

	if(params.motionMatchingEnabled && db.HasFeatures())
	{
		if(needSearch)
		{
			uint32_t bestSample = 0;
			float score = 0.0f, qms = 0.0f;
			const int bestClip = RunSearch(db, physics, params, bestSample, score, qms);
			m_lastScore = score;
			m_lastQueryMs = qms;

			if(bestClip >= 0)
			{
				const MislClipInfo * bc = db.GetClip((uint32_t)bestClip);
				const float newFrame = (float)(bestSample - bc->localStart);
				const bool sameNearby = (bestClip == m_curClip && fabsf(newFrame - m_curFrame) < 3.0f);
				if(!sameNearby)
				{
					m_curClip = bestClip;
					m_curFrame = newFrame;
					res.discontinuity = true;
				}
			}
		}
	}
	else
	{
		// Clean 8-direction deterministic selection (Walk / Run / Sprint neutral loops)
		// Preserve last movement direction during deceleration so releasing W/S never snaps to another direction
		if(physics.hasInput)
			m_lastDir8 = Dir8FromLocal(physics.desiredLocalDirX, physics.desiredLocalDirY);
		const int dir8 = m_lastDir8;
		const int fb = db.FindFallbackClip(gait, kKindLoop, dir8);
		m_lastScore = 0.0f;
		m_lastQueryMs = 0.0f;
		if(fb >= 0 && fb != m_curClip)
		{
			// Preserve normalized cycle phase when switching direction in the same gait
			float phase = 0.0f;
			if(m_curClip >= 0 && !gaitChanged)
			{
				const MislClipInfo * prevC = db.GetClip((uint32_t)m_curClip);
				if(prevC && prevC->frameCount > 1)
					phase = ClampF(m_curFrame / (float)(prevC->frameCount - 1), 0.0f, 1.0f);
			}
			const MislClipInfo * nextC = db.GetClip((uint32_t)fb);
			m_curClip = fb;
			m_curFrame = nextC && nextC->frameCount > 1 ? phase * (float)(nextC->frameCount - 1) : 0.0f;
			res.discontinuity = true;
		}
	}

	if(m_curClip < 0) return res;
	const MislClipInfo * clip = db.GetClip((uint32_t)m_curClip);
	if(!clip || clip->frameCount < 2) { m_curClip = -1; return res; }

	// Compute dynamic playback rate (Speed Matching)
	float pbRate = 1.0f;
	if(params.speedMatchingEnabled && clip->kind == kKindLoop && clip->clipSpeed > 25.0f && physics.speedXY > 40.0f)
	{
		pbRate = ClampF(physics.speedXY / clip->clipSpeed, params.rateMin, params.rateMax);
	}
	pbRate *= ClampF(params.userSpeedMult, 0.25f, 2.5f);

	// Advance frame cursor
	const float maxFrame = (float)(clip->frameCount - 1);
	const float first = params.trimEnabled ? maxFrame * ClampF(params.trimStartPct, 0.0f, 90.0f) / 100.0f : 0.0f;
	const float last = params.trimEnabled ? maxFrame * ClampF(params.trimEndPct, 10.0f, 100.0f) / 100.0f : maxFrame;
	const float span = (last - first) > 1.0f ? (last - first) : maxFrame;

	m_curFrame += dt * clip->sampleRate * pbRate;
	if(clip->loop)
	{
		if(m_curFrame >= last || m_curFrame < first)
		{
			m_curFrame = first + fmodf(m_curFrame - first, span);
			if(m_curFrame < first) m_curFrame += span;
		}
	}
	else
	{
		if(m_curFrame >= last)
		{
			// Non-loop clip finished (e.g. start/transition) -> force immediate re-search into loop
			m_curFrame = last;
			m_searchTimer = 10.0f;
		}
	}

	const uint32_t fA = (uint32_t)m_curFrame;
	const uint32_t fB = (fA + 1 < clip->frameCount) ? (fA + 1) : (clip->loop ? (uint32_t)first : fA);
	const float alpha = ClampF(m_curFrame - (float)fA, 0.0f, 1.0f);

	res.active = true;
	res.clipIndex = m_curClip;
	res.frameA = clip->localStart + fA;
	res.frameB = clip->localStart + fB;
	res.alpha = alpha;
	res.playbackRate = pbRate;
	res.matchScore = m_lastScore;
	res.queryMs = m_lastQueryMs;
	res.contactL = db.ContactLeft(res.frameA);
	res.contactR = db.ContactRight(res.frameA);
	return res;
}
