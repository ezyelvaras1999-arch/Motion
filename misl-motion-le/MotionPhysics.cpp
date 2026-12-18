#include "MotionPhysics.h"
#include "Engine.h"
#include "SceneHooks.h"

#include <windows.h>
#include <math.h>
#include <string.h>

namespace
{
	constexpr float kPi = 3.14159265358979323846f;
	constexpr float kRad2Deg = 57.295779513f;
	constexpr float kDeg2Rad = 0.01745329252f;

	float ClampF(float v, float lo, float hi)
	{
		return v < lo ? lo : (v > hi ? hi : v);
	}

	float WrapAngle(float a)
	{
		while(a > kPi) a -= 2.0f * kPi;
		while(a < -kPi) a += 2.0f * kPi;
		return a;
	}

	// Critically damped spring damper (Holden / Orange Duck)
	// Halflife is time in seconds for error to decay to 50%.
	void SpringDamperExact(float & x, float & v, float xGoal, float halflife, float dt)
	{
		if(halflife < 1e-4f || dt <= 0.0f) { x = xGoal; v = 0.0f; return; }
		const float y = (4.0f * 0.69314718f) / (halflife + 1e-5f) * 0.5f; // ~1.386 / halflife
		const float j0 = x - xGoal;
		const float j1 = v + j0 * y;
		const float eydt = expf(-y * dt);
		x = eydt * (j0 + j1 * dt) + xGoal;
		v = eydt * (v - j1 * y * dt);
	}

	float ExpSmooth(float cur, float target, float halflife, float dt)
	{
		if(halflife < 1e-4f || dt <= 0.0f) return target;
		const float alpha = 1.0f - expf(-0.69314718f * dt / halflife);
		return cur + (target - cur) * alpha;
	}

	void ReadInputDir(UInt32 flags, float & outX, float & outY, bool & outHasInput)
	{
		static DWORD s_lastKeyInputMs = 0;
		const DWORD nowMs = GetTickCount();
		const bool keyW = (GetAsyncKeyState('W') & 0x8000) != 0;
		const bool keyS = (GetAsyncKeyState('S') & 0x8000) != 0;
		const bool keyA = (GetAsyncKeyState('A') & 0x8000) != 0;
		const bool keyD = (GetAsyncKeyState('D') & 0x8000) != 0;

		float x = 0.0f, y = 0.0f;
		if(keyW || keyS || keyA || keyD)
		{
			s_lastKeyInputMs = nowMs;
			if(keyW && !keyS) y += 1.0f;
			else if(keyS && !keyW) y -= 1.0f;
			if(keyD && !keyA) x += 1.0f;
			else if(keyA && !keyD) x -= 1.0f;
		}
		else if(s_lastKeyInputMs == 0 || (nowMs - s_lastKeyInputMs) >= 1500)
		{
			const bool f = (flags & Engine::kFlag1_MovingForward) != 0;
			const bool b = (flags & Engine::kFlag1_MovingBack) != 0;
			const bool l = (flags & Engine::kFlag1_MovingLeft) != 0;
			const bool r = (flags & Engine::kFlag1_MovingRight) != 0;
			if(f && !b) y += 1.0f;
			else if(b && !f) y -= 1.0f;
			if(r && !l) x += 1.0f;
			else if(l && !r) x -= 1.0f;
		}

		const float len = sqrtf(x * x + y * y);
		if(len > 0.01f)
		{
			outX = x / len;
			outY = y / len;
			outHasInput = true;
		}
		else
		{
			outX = 0.0f;
			outY = 0.0f;
			outHasInput = false;
		}
	}
}

MotionPhysics::MotionPhysics()
{
	Reset();
}

void MotionPhysics::Reset()
{
	m_initialized = false;
	memset(m_prevPos, 0, sizeof(m_prevPos));
	m_prevActorYaw = 0.0f;
	memset(m_smoothedVel, 0, sizeof(m_smoothedVel));
	memset(m_velSpringPos, 0, sizeof(m_velSpringPos));
	memset(m_velSpringVel, 0, sizeof(m_velSpringVel));
	memset(m_prevLocalVel, 0, sizeof(m_prevLocalVel));
	memset(m_smoothedAccel, 0, sizeof(m_smoothedAccel));
	m_smoothedSlope = 0.0f;
	m_smoothedLeanPitch = 0.0f;
	m_smoothedLeanRoll = 0.0f;
	m_smoothedYawRate = 0.0f;
	m_bodyYawOffset = 0.0f;
	m_bodyYawVel = 0.0f;
	m_comDrop = 0.0f;
	m_comDropVel = 0.0f;
	m_anklePitchBias = 0.0f;
	m_footCompression = 0.0f;
	m_groundSpeedRatio = 0.0f;
	memset(&m_state, 0, sizeof(m_state));
	m_state.desiredGait = kGaitIdle;
	m_state.terrain = kTerrainLevel;
}

void MotionPhysics::Update(float dt, const MotionPhysicsParams & params, bool eligible, bool forceSprint)
{
	Actor * player = Engine::Player();
	if(!player || !Engine::ActorIsBuilt(player))
	{
		Reset();
		return;
	}

	if(dt < 1e-4f) dt = 1.0f / 60.0f;
	if(dt > 0.08f) dt = 0.08f;

	const NiPoint3 & pos = Engine::Position((TESObjectREFR *)player);
	const NiPoint3 & rot = Engine::Rotation((TESObjectREFR *)player);
	const UInt32 flags = Engine::ActorFlags1(player);

	float fx = 0.0f, fy = 1.0f;
	float actorYaw = rot.z;
	if(SceneHooksRootForward(&fx, &fy))
		actorYaw = atan2f(fx, fy);
	else
	{
		fx = sinf(actorYaw);
		fy = cosf(actorYaw);
	}
	// Right vector perpendicular to forward (fx, fy) in Skyrim XY: (fy, -fx)
	const float rx = fy;
	const float ry = -fx;

	if(!m_initialized)
	{
		m_prevPos[0] = pos.x; m_prevPos[1] = pos.y; m_prevPos[2] = pos.z;
		m_prevActorYaw = actorYaw;
		m_initialized = true;
	}

	// Measure world velocity: prefer Havok CharController linear velocity, fallback to position delta
	float rawVel[3] = { 0.0f, 0.0f, 0.0f };
	bool haveCtrlVel = false;
	void * ctrl = Engine::CharController(player);
	if(ctrl)
	{
		float hkVel[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		Engine::ControllerGetLinearVelocity(ctrl, hkVel);
		const float invScale = Engine::HavokScaleInverse();
		if(hkVel[0] == hkVel[0] && hkVel[1] == hkVel[1] && hkVel[2] == hkVel[2])
		{
			rawVel[0] = hkVel[0] * invScale;
			rawVel[1] = hkVel[1] * invScale;
			rawVel[2] = hkVel[2] * invScale;
			if(fabsf(rawVel[0]) < 3000.0f && fabsf(rawVel[1]) < 3000.0f && fabsf(rawVel[2]) < 3000.0f)
				haveCtrlVel = true;
		}
	}
	if(!haveCtrlVel)
	{
		rawVel[0] = (pos.x - m_prevPos[0]) / dt;
		rawVel[1] = (pos.y - m_prevPos[1]) / dt;
		rawVel[2] = (pos.z - m_prevPos[2]) / dt;
	}
	// Also guard against teleport/cell-load spikes
	const float posDeltaSq = (pos.x - m_prevPos[0]) * (pos.x - m_prevPos[0]) + (pos.y - m_prevPos[1]) * (pos.y - m_prevPos[1]);
	if(posDeltaSq > 40000.0f) // > 200 units in one tick -> teleport
	{
		rawVel[0] = rawVel[1] = rawVel[2] = 0.0f;
		m_smoothedVel[0] = m_smoothedVel[1] = m_smoothedVel[2] = 0.0f;
	}

	m_prevPos[0] = pos.x; m_prevPos[1] = pos.y; m_prevPos[2] = pos.z;

	const float yawDelta = WrapAngle(actorYaw - m_prevActorYaw);
	m_prevActorYaw = actorYaw;
	const float rawYawRate = ClampF(yawDelta / dt, -12.0f, 12.0f);
	m_smoothedYawRate = ExpSmooth(m_smoothedYawRate, rawYawRate, 0.06f, dt);

	// Smooth measured velocity slightly to filter Havok jitter
	for(int i = 0; i < 3; ++i)
		m_smoothedVel[i] = ExpSmooth(m_smoothedVel[i], rawVel[i], 0.035f, dt);

	const float speedXY = sqrtf(m_smoothedVel[0] * m_smoothedVel[0] + m_smoothedVel[1] * m_smoothedVel[1]);
	const float localVelX = m_smoothedVel[0] * rx + m_smoothedVel[1] * ry;
	const float localVelY = m_smoothedVel[0] * fx + m_smoothedVel[1] * fy;

	// Input & desired gait
	float inX = 0.0f, inY = 0.0f;
	bool hasInput = false;
	ReadInputDir(flags, inX, inY, hasInput);

	const bool shiftHeld = forceSprint || ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) || ((flags & Engine::kFlag1_Sprinting) != 0);
	const bool walkFlag = params.baseGaitWalk && !shiftHeld;

	MislGait desiredGait = kGaitIdle;
	float targetSpeed = 0.0f;
	if(eligible && hasInput)
	{
		if(shiftHeld && inY > 0.1f)
		{
			desiredGait = kGaitSprint;
			targetSpeed = 500.0f;
		}
		else if(walkFlag)
		{
			desiredGait = kGaitWalk;
			targetSpeed = 95.0f;
		}
		else
		{
			desiredGait = kGaitRun;
			targetSpeed = 350.0f;
		}
	}
	else if(eligible && speedXY > params.idleSpeedThreshold)
	{
		desiredGait = (speedXY < 170.0f) ? kGaitWalk : ((speedXY > 430.0f) ? kGaitSprint : kGaitRun);
		targetSpeed = speedXY;
	}

	// Desired world velocity (for trajectory prediction)
	const float desiredWorldDirX = inX * rx + inY * fx;
	const float desiredWorldDirY = inX * ry + inY * fy;
	const float desiredVelX = hasInput ? desiredWorldDirX * targetSpeed : 0.0f;
	const float desiredVelY = hasInput ? desiredWorldDirY * targetSpeed : 0.0f;

	// Spring-damper velocity & future trajectory prediction (0.2s, 0.4s, 0.6s)
	const float accelHL = ClampF(params.accelerationHalfLife, 0.04f, 0.60f);
	float predVelX = localVelX;
	float predVelY = localVelY;
	float predAccX = m_smoothedAccel[0];
	float predAccY = m_smoothedAccel[1];

	// Local desired velocity
	const float localDesVelX = hasInput ? inX * targetSpeed : 0.0f;
	const float localDesVelY = hasInput ? inY * targetSpeed : 0.0f;

	static const float kTrajTimes[3] = { 0.20f, 0.40f, 0.60f };
	const float y = (4.0f * 0.69314718f) / (accelHL + 1e-5f) * 0.5f;
	for(int i = 0; i < 3; ++i)
	{
		const float t = kTrajTimes[i];
		const float eydt = expf(-y * t);
		const float j0x = predVelX - localDesVelX;
		const float j1x = predAccX + j0x * y;
		const float j0y = predVelY - localDesVelY;
		const float j1y = predAccY + j0y * y;

		// Analytical integral of velocity spring from 0 to t
		// x(t) = v_goal * t + (1/y)*(2*j0 + j1/y) - eydt * ( (2*j0 + j1/y)/y + j1*t/y ) ...
		// Simple accurate 4-step sub-integration over [0, t]:
		float px = 0.0f, py = 0.0f;
		float svx = predVelX, svy = predVelY;
		float sax = predAccX, say = predAccY;
		const int steps = 4;
		const float sdt = t / steps;
		for(int s = 0; s < steps; ++s)
		{
			SpringDamperExact(svx, sax, localDesVelX, accelHL, sdt);
			SpringDamperExact(svy, say, localDesVelY, accelHL, sdt);
			px += svx * sdt;
			py += svy * sdt;
		}
		m_state.trajectory[i].posX = px;
		m_state.trajectory[i].posY = py;

		const float speedPred = sqrtf(svx * svx + svy * svy);
		if(speedPred > 15.0f)
		{
			m_state.trajectory[i].dirX = svx / speedPred;
			m_state.trajectory[i].dirY = svy / speedPred;
		}
		else if(hasInput)
		{
			m_state.trajectory[i].dirX = inX;
			m_state.trajectory[i].dirY = inY;
		}
		else
		{
			m_state.trajectory[i].dirX = 0.0f;
			m_state.trajectory[i].dirY = 1.0f;
		}
		(void)eydt; (void)j1x; (void)j1y;
	}

	// Acceleration in actor-local space (used for lean!)
	const float rawAx = (localVelX - m_prevLocalVel[0]) / dt;
	const float rawAy = (localVelY - m_prevLocalVel[1]) / dt;
	m_prevLocalVel[0] = localVelX;
	m_prevLocalVel[1] = localVelY;

	m_smoothedAccel[0] = ExpSmooth(m_smoothedAccel[0], ClampF(rawAx, -1200.0f, 1200.0f), 0.10f, dt);
	m_smoothedAccel[1] = ExpSmooth(m_smoothedAccel[1], ClampF(rawAy, -1200.0f, 1200.0f), 0.10f, dt);

	// Slope estimation from vertical vs horizontal velocity when grounded
	float rawSlopeDeg = 0.0f;
	if(eligible && speedXY > 25.0f)
	{
		rawSlopeDeg = atan2f(m_smoothedVel[2], speedXY) * kRad2Deg;
		rawSlopeDeg = ClampF(rawSlopeDeg, -params.maxSlopeDegrees, params.maxSlopeDegrees);
	}
	m_smoothedSlope = ExpSmooth(m_smoothedSlope, rawSlopeDeg, 0.15f, dt);

	MislTerrain terrain = kTerrainLevel;
	if(m_smoothedSlope > 7.5f) terrain = kTerrainUphill;
	else if(m_smoothedSlope < -7.5f) terrain = kTerrainDownhill;

	// Procedural lean:
	// - Forward acceleration pitches body forward (+pitch), braking pitches back
	// - Uphill slope pitches body slightly forward (+pitch), downhill slightly back
	// - Centripetal acceleration (speed * yawRate) + lateral accel rolls/banks body into the turn!
	float targetLeanPitch = 0.0f;
	float targetLeanRoll = 0.0f;
	if(eligible)
	{
		const float accelPitch = ClampF(m_smoothedAccel[1] * 0.00028f, -0.18f, 0.18f);
		const float speedPitch = ClampF((speedXY / 500.0f) * 0.05f, 0.0f, 0.06f);
		const float slopePitch = ClampF((m_smoothedSlope * kDeg2Rad) * 0.35f * params.slopeStrength, -0.22f, 0.22f);
		targetLeanPitch = (accelPitch + speedPitch) * params.leanStrength + slopePitch;

		// Centripetal: turning right (yawRate > 0) while moving forward banks right (+roll)
		const float centripetal = ClampF((localVelY * m_smoothedYawRate) * 0.00018f, -0.18f, 0.18f);
		const float lateralLean = ClampF(m_smoothedAccel[0] * 0.00022f, -0.14f, 0.14f);
		targetLeanRoll = (centripetal + lateralLean) * params.leanStrength;
	}
	m_smoothedLeanPitch = ExpSmooth(m_smoothedLeanPitch, targetLeanPitch, 0.09f, dt);
	m_smoothedLeanRoll = ExpSmooth(m_smoothedLeanRoll, targetLeanRoll, 0.09f, dt);

	// Vanilla forward-facing movement: keep bodyYawOffset at 0 (no TDM body turning)
	float targetBodyYaw = 0.0f;
	const float maxStep = params.turnDegreesPerSecond * kDeg2Rad * dt;
	const float prevBodyYaw = m_bodyYawOffset;
	SpringDamperExact(m_bodyYawOffset, m_bodyYawVel, targetBodyYaw, ClampF(params.angularHalfLife, 0.04f, 0.5f), dt);
	if(fabsf(m_bodyYawOffset - prevBodyYaw) > maxStep && maxStep > 1e-5f)
		m_bodyYawOffset = prevBodyYaw + (m_bodyYawOffset > prevBodyYaw ? maxStep : -maxStep);

	// Ground contact, weight & impulse physics (always active when eligible)
	const float speedRatio = ClampF(speedXY / 350.0f, 0.0f, 1.6f);
	m_groundSpeedRatio = ExpSmooth(m_groundSpeedRatio, eligible ? speedRatio : 0.0f, 0.08f, dt);

	float targetComDrop = 0.0f;
	float targetAnkleBias = 0.0f;
	float targetCompression = 0.0f;
	if(eligible)
	{
		const float accelMag = sqrtf(m_smoothedAccel[0] * m_smoothedAccel[0] + m_smoothedAccel[1] * m_smoothedAccel[1]);
		// Push-off dip on acceleration and stronger settle dip on hard braking
		const float pushLoad = ClampF(m_smoothedAccel[1] / 600.0f, 0.0f, 1.0f);
		const float brakeLoad = ClampF(-m_smoothedAccel[1] / 520.0f, 0.0f, 1.0f);
		const float lateralLoad = ClampF(fabsf(m_smoothedAccel[0]) / 650.0f, 0.0f, 1.0f);
		const float slopeAbsRad = fabsf(m_smoothedSlope) * kDeg2Rad;

		// Lower center of gravity slightly with speed, slopes, acceleration push and braking
		targetComDrop = -1.2f * ClampF(m_groundSpeedRatio - 0.15f, 0.0f, 1.2f)
		                - 1.8f * pushLoad
		                - 2.6f * brakeLoad
		                - 1.1f * lateralLoad
		                - 1.8f * ClampF(slopeAbsRad, 0.0f, 0.55f);
		targetComDrop = ClampF(targetComDrop, -5.2f, 0.5f);

		// Ankle pitch: dorsiflex going uphill / braking (heel plant), plantarflex pushing off / downhill
		targetAnkleBias = ClampF(m_smoothedSlope * kDeg2Rad * 0.45f, -0.22f, 0.22f)
		                + brakeLoad * 0.12f
		                - pushLoad * 0.10f;
		targetAnkleBias = ClampF(targetAnkleBias, -0.26f, 0.26f);

		// Knee/ankle loading factor during impulse changes (start, stop, sharp cut)
		targetCompression = ClampF(accelMag / 550.0f, 0.0f, 1.0f) * 0.75f
		                  + ClampF(slopeAbsRad * 0.9f, 0.0f, 0.35f);
		targetCompression = ClampF(targetCompression, 0.0f, 1.0f);
	}
	SpringDamperExact(m_comDrop, m_comDropVel, targetComDrop, 0.09f, dt);
	m_anklePitchBias = ExpSmooth(m_anklePitchBias, targetAnkleBias, 0.07f, dt);
	m_footCompression = ExpSmooth(m_footCompression, targetCompression, 0.06f, dt);

	// Fill output state
	m_state.pos[0] = pos.x; m_state.pos[1] = pos.y; m_state.pos[2] = pos.z;
	m_state.worldVel[0] = m_smoothedVel[0];
	m_state.worldVel[1] = m_smoothedVel[1];
	m_state.worldVel[2] = m_smoothedVel[2];
	m_state.speedXY = speedXY;
	m_state.localVelX = localVelX;
	m_state.localVelY = localVelY;
	m_state.actorYaw = actorYaw;
	m_state.yawRate = m_smoothedYawRate;
	m_state.desiredSpeed = targetSpeed;
	m_state.desiredLocalDirX = inX;
	m_state.desiredLocalDirY = inY;
	m_state.hasInput = hasInput;
	m_state.shiftHeld = shiftHeld;
	m_state.desiredGait = desiredGait;
	m_state.slopeDegrees = m_smoothedSlope;
	m_state.terrain = terrain;
	m_state.leanPitch = m_smoothedLeanPitch;
	m_state.leanRoll = m_smoothedLeanRoll;
	m_state.bodyYawOffset = m_bodyYawOffset;
	m_state.comDrop = m_comDrop;
	m_state.anklePitchBias = m_anklePitchBias;
	m_state.footCompression = m_footCompression;
	m_state.groundSpeedRatio = m_groundSpeedRatio;
	(void)desiredVelX; (void)desiredVelY;
}
