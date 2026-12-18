#pragma once

#include "MislDatabase.h"

struct TrajectoryPoint
{
	float posX;   // actor-local right (Skyrim units)
	float posY;   // actor-local forward (Skyrim units)
	float dirX;   // actor-local facing X
	float dirY;   // actor-local facing Y
};

struct MotionPhysicsParams
{
	float accelerationHalfLife;   // default 0.18s
	float angularHalfLife;        // default 0.12s
	float turnDegreesPerSecond;   // default 300.0 deg/s
	float maxSlopeDegrees;        // default 45.0 deg
	float idleSpeedThreshold;     // default 20.0 u/s
	float leanStrength;           // default 1.0 (0..2)
	float slopeStrength;          // default 1.0 (0..2)
	bool baseGaitWalk;
};

struct MotionPhysicsState
{
	// World & local kinematics
	float pos[3];
	float worldVel[3];
	float speedXY;
	float localVelX;              // +right
	float localVelY;              // +forward
	float actorYaw;               // radians (0 = +Y North, +PI/2 = +X East)
	float yawRate;                // rad/s
	float desiredSpeed;
	float desiredLocalDirX;       // +right
	float desiredLocalDirY;       // +forward
	bool hasInput;
	bool shiftHeld;
	MislGait desiredGait;

	// Slope & lean (radians)
	float slopeDegrees;           // +uphill, -downhill
	MislTerrain terrain;
	float leanPitch;              // +forward pitch (rad)
	float leanRoll;               // +right bank (rad)
	float bodyYawOffset;          // smoothed body yaw offset relative to actor root (rad)

	// Ground contact, weight & impulse physics
	float comDrop;                // vertical COM offset (Skyrim units, negative = crouch/load)
	float anklePitchBias;         // ankle pitch bias (rad, +dorsiflex/uphill, -pushoff/downhill)
	float footCompression;        // 0..1 knee/pelvis loading during push-off & braking
	float groundSpeedRatio;       // smoothed speedXY / 350.0f

	// 3-point future trajectory in actor-local space (t = 0.2s, 0.4s, 0.6s)
	TrajectoryPoint trajectory[3];
};

class MotionPhysics
{
public:
	MotionPhysics();
	void Reset();
	void Update(float dt, const MotionPhysicsParams & params, bool eligible, bool forceSprint = false);

	const MotionPhysicsState & State() const { return m_state; }

private:
	bool m_initialized;
	float m_prevPos[3];
	float m_prevActorYaw;
	float m_smoothedVel[3];
	float m_velSpringPos[3];
	float m_velSpringVel[3];
	float m_prevLocalVel[2];
	float m_smoothedAccel[2];
	float m_smoothedSlope;
	float m_smoothedLeanPitch;
	float m_smoothedLeanRoll;
	float m_smoothedYawRate;
	float m_bodyYawOffset;
	float m_bodyYawVel;
	float m_comDrop;
	float m_comDropVel;
	float m_anklePitchBias;
	float m_footCompression;
	float m_groundSpeedRatio;
	MotionPhysicsState m_state;
};
