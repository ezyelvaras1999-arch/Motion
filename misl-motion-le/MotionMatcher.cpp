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

	int GroupIndexForGait(MislGait g)
	{
		if(g == kGaitWalk) return 1;
		if(g == kGaitRun) return 2;
		if(g == kGaitSprint) return 3;
		return 0;
	}

	int PhaseIndexForClipKind(MislClipKind k)
	{
		if(k == kKindStart) return 0;
		if(k == kKindStop) return 2;
		if(k == kKindTransition) return 3;
		return 1; // Loop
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
	m_phase = kPhaseNone;
	m_activeGait = kGaitIdle;
	m_stopGait = kGaitIdle;
	m_lastGait = kGaitIdle;
	m_lastDir8 = kDirF;
	m_clipFinished = false;
	m_lastScore = 0.0f;
	m_lastQueryMs = 0.0f;
	m_trajUnitScale = 1.0f;
	m_unitScaleReady = false;
}

void MotionMatcher::CalibrateUnits(const MislDatabase & db)
{
	if(m_unitScaleReady || !db.HasFeatures()) return;
	const float * sc = db.FeatureScale();
	float maxPosScale = 0.0f;
	for(int i = 0; i < 6; ++i)
	{
		if(sc[i] > maxPosScale) maxPosScale = sc[i];
	}
	if(maxPosScale > 0.01f && maxPosScale < 5.0f)
		m_trajUnitScale = 1.0f / 69.99125f; // Skyrim units -> meters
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
		qNorm[idx] = (rawTraj[idx] - mean[idx]) * scale[idx];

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
	const int wantDir8 = physics.hasInput ? Dir8FromLocal(physics.desiredLocalDirX, physics.desiredLocalDirY) : m_lastDir8;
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

	if(physics.hasInput)
		m_lastDir8 = Dir8FromLocal(physics.desiredLocalDirX, physics.desiredLocalDirY);

	const MislGait gait = physics.desiredGait;

	// Check if character is completely idle (no input, low speed, and not finishing a Stop clip)
	if(!physics.hasInput && physics.speedXY < 10.0f && (m_phase != kPhaseStop || m_clipFinished))
	{
		m_curClip = -1;
		m_curFrame = 0.0f;
		m_phase = kPhaseNone;
		m_activeGait = kGaitIdle;
		m_stopGait = kGaitIdle;
		m_lastGait = kGaitIdle;
		m_clipFinished = false;
		return res;
	}

	const MislGait checkGait = (!physics.hasInput && m_phase == kPhaseStop && m_stopGait != kGaitIdle) ? m_stopGait : gait;
	const int checkGroupIdx = GroupIndexForGait(checkGait);
	if(!params.groupEnabled[checkGroupIdx])
	{
		m_curClip = -1;
		m_phase = kPhaseNone;
		m_clipFinished = false;
		return res;
	}

	const bool gaitChanged = (gait != m_lastGait);
	m_lastGait = gait;

	m_searchTimer += dt;
	const float searchInterval = params.searchHz > 0.5f ? (1.0f / params.searchHz) : 0.1f;
	bool needSearch = (m_curClip < 0) || gaitChanged;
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
					m_clipFinished = false;
					res.discontinuity = true;
				}
			}
		}
	}
	else
	{
		// Deterministic 8-direction Start -> Loop -> Transition -> Stop state machine
		m_lastScore = 0.0f;
		m_lastQueryMs = 0.0f;

		if(physics.hasInput)
		{
			const MislGait targetGait = (gait == kGaitIdle) ? kGaitRun : gait;

			if(m_phase == kPhaseNone || m_phase == kPhaseStop || m_curClip < 0)
			{
				// Idle or interrupting a Stop -> play Start clip first
				int nextClip = db.FindFallbackClip(targetGait, kKindStart, m_lastDir8);
				PhaseState nextPhase = kPhaseStart;
				if(nextClip < 0)
				{
					nextClip = db.FindFallbackClip(targetGait, kKindLoop, m_lastDir8);
					nextPhase = kPhaseLoop;
				}
				if(nextClip >= 0)
				{
					m_curClip = nextClip;
					m_curFrame = 0.0f;
					m_phase = nextPhase;
					m_activeGait = targetGait;
					m_clipFinished = false;
					res.discontinuity = true;
				}
			}
			else if(m_phase == kPhaseStart)
			{
				if(m_clipFinished)
				{
					// Start finished -> enter Loop
					const int loopClip = db.FindFallbackClip(targetGait, kKindLoop, m_lastDir8);
					if(loopClip >= 0)
					{
						m_curClip = loopClip;
						m_curFrame = 0.0f;
						m_phase = kPhaseLoop;
						m_activeGait = targetGait;
						m_clipFinished = false;
						res.discontinuity = true;
					}
				}
				else if(targetGait != m_activeGait)
				{
					// Gait changed mid-Start -> Transition or new Loop
					int nextClip = db.FindTransitionClip(m_activeGait, targetGait);
					PhaseState nextPhase = kPhaseTransition;
					if(nextClip < 0)
					{
						nextClip = db.FindFallbackClip(targetGait, kKindLoop, m_lastDir8);
						nextPhase = kPhaseLoop;
					}
					if(nextClip >= 0)
					{
						m_curClip = nextClip;
						m_curFrame = 0.0f;
						m_phase = nextPhase;
						m_activeGait = targetGait;
						m_clipFinished = false;
						res.discontinuity = true;
					}
				}
				else
				{
					// Same gait: if direction changed during Start, switch Start clip preserving progress
					const int startClip = db.FindFallbackClip(targetGait, kKindStart, m_lastDir8);
					if(startClip >= 0 && startClip != m_curClip)
					{
						const MislClipInfo * prevC = db.GetClip((uint32_t)m_curClip);
						const MislClipInfo * nextC = db.GetClip((uint32_t)startClip);
						float phase = (prevC && prevC->frameCount > 1) ? ClampF(m_curFrame / (float)(prevC->frameCount - 1), 0.0f, 1.0f) : 0.0f;
						m_curClip = startClip;
						m_curFrame = (nextC && nextC->frameCount > 1) ? phase * (float)(nextC->frameCount - 1) : 0.0f;
						res.discontinuity = true;
					}
				}
			}
			else if(m_phase == kPhaseTransition)
			{
				if(m_clipFinished)
				{
					const int loopClip = db.FindFallbackClip(targetGait, kKindLoop, m_lastDir8);
					if(loopClip >= 0)
					{
						m_curClip = loopClip;
						m_curFrame = 0.0f;
						m_phase = kPhaseLoop;
						m_activeGait = targetGait;
						m_clipFinished = false;
						res.discontinuity = true;
					}
				}
			}
			else // kPhaseLoop
			{
				if(targetGait != m_activeGait)
				{
					int nextClip = db.FindTransitionClip(m_activeGait, targetGait);
					PhaseState nextPhase = kPhaseTransition;
					if(nextClip < 0)
					{
						nextClip = db.FindFallbackClip(targetGait, kKindLoop, m_lastDir8);
						nextPhase = kPhaseLoop;
					}
					if(nextClip >= 0)
					{
						m_curClip = nextClip;
						m_curFrame = 0.0f;
						m_phase = nextPhase;
						m_activeGait = targetGait;
						m_clipFinished = false;
						res.discontinuity = true;
					}
				}
				else
				{
					const int loopClip = db.FindFallbackClip(targetGait, kKindLoop, m_lastDir8);
					if(loopClip >= 0 && loopClip != m_curClip)
					{
						float phase = 0.0f;
						const MislClipInfo * prevC = db.GetClip((uint32_t)m_curClip);
						if(prevC && prevC->frameCount > 1)
							phase = ClampF(m_curFrame / (float)(prevC->frameCount - 1), 0.0f, 1.0f);
						const MislClipInfo * nextC = db.GetClip((uint32_t)loopClip);
						m_curClip = loopClip;
						m_curFrame = (nextC && nextC->frameCount > 1) ? phase * (float)(nextC->frameCount - 1) : 0.0f;
						m_clipFinished = false;
						res.discontinuity = true;
					}
				}
			}
		}
		else
		{
			// No input: decelerate with Stop clip in locked m_lastDir8, then release to native idle
			if(m_phase == kPhaseStart || m_phase == kPhaseLoop || m_phase == kPhaseTransition)
			{
				if(physics.speedXY > 20.0f)
				{
					const MislGait sg = (m_activeGait != kGaitIdle) ? m_activeGait : gait;
					const int stopClip = db.FindFallbackClip(sg, kKindStop, m_lastDir8);
					if(stopClip >= 0)
					{
						m_curClip = stopClip;
						m_curFrame = 0.0f;
						m_phase = kPhaseStop;
						m_stopGait = sg;
						m_clipFinished = false;
						res.discontinuity = true;
					}
					else if(physics.speedXY < 15.0f)
					{
						m_curClip = -1;
						m_phase = kPhaseNone;
						return res;
					}
				}
				else
				{
					m_curClip = -1;
					m_phase = kPhaseNone;
					m_activeGait = kGaitIdle;
					m_clipFinished = false;
					return res;
				}
			}
			else if(m_phase == kPhaseStop)
			{
				if(m_clipFinished || physics.speedXY < 10.0f)
				{
					m_curClip = -1;
					m_curFrame = 0.0f;
					m_phase = kPhaseNone;
					m_activeGait = kGaitIdle;
					m_stopGait = kGaitIdle;
					m_clipFinished = false;
					return res;
				}
			}
		}
	}

	if(m_curClip < 0) return res;
	const MislClipInfo * clip = db.GetClip((uint32_t)m_curClip);
	if(!clip || clip->frameCount < 2) { m_curClip = -1; m_phase = kPhaseNone; return res; }

	// Per-group, per-phase speed & trim lookup
	MislGait cfgGait = clip->gait;
	if(cfgGait == kGaitTransition) cfgGait = (m_activeGait != kGaitIdle) ? m_activeGait : gait;
	const int grpIdx = GroupIndexForGait(cfgGait);
	const int phIdx = PhaseIndexForClipKind(clip->kind);
	const MotionPhaseConfig & pcfg = params.phaseConfig[grpIdx][phIdx];

	// Compute dynamic playback rate (Speed Matching on loops + per-phase user multiplier)
	float pbRate = 1.0f;
	if(params.speedMatchingEnabled && clip->kind == kKindLoop && clip->clipSpeed > 25.0f && physics.speedXY > 40.0f)
	{
		pbRate = ClampF(physics.speedXY / clip->clipSpeed, params.rateMin, params.rateMax);
	}
	pbRate *= ClampF(pcfg.speedMult, 0.25f, 2.5f);

	// Advance frame cursor
	const float maxFrame = (float)(clip->frameCount - 1);
	const float first = pcfg.trimEnabled ? maxFrame * ClampF(pcfg.trimStartPct, 0.0f, 90.0f) / 100.0f : 0.0f;
	float last = pcfg.trimEnabled ? maxFrame * ClampF(pcfg.trimEndPct, 10.0f, 100.0f) / 100.0f : maxFrame;
	if(!pcfg.trimEnabled && m_phase == kPhaseStart && maxFrame > 12.0f)
		last = maxFrame * 0.60f;
	const float span = (last - first) > 1.0f ? (last - first) : maxFrame;

	if(m_curFrame < first) m_curFrame = first;
	const float stepDt = dt > 0.05f ? 0.05f : dt;
	m_curFrame += stepDt * clip->sampleRate * pbRate;

	const bool shouldLoop = clip->loop && (m_phase == kPhaseLoop || params.motionMatchingEnabled);
	if(shouldLoop)
	{
		if(m_curFrame >= last || m_curFrame < first)
		{
			m_curFrame = first + fmodf(m_curFrame - first, span);
			if(m_curFrame < first) m_curFrame += span;
			// Smooth any end-to-start loop seam with inertialization instead of hard snapping
			res.discontinuity = true;
		}
	}
	else
	{
		if(m_curFrame >= last)
		{
			m_curFrame = last;
			m_clipFinished = true;
			m_searchTimer = 10.0f;
		}
	}

	const uint32_t fA = (uint32_t)m_curFrame;
	const uint32_t fB = (fA + 1 < clip->frameCount) ? (fA + 1) : (shouldLoop ? (uint32_t)first : fA);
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
