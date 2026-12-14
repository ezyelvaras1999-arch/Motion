#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>

enum MislGait
{
	kGaitIdle = 0,
	kGaitWalk = 1,
	kGaitRun = 2,
	kGaitSprint = 3,
	kGaitTransition = 4,
	kGaitCount = 5
};

enum MislClipKind
{
	kKindIdle = 0,
	kKindStart = 1,
	kKindLoop = 2,
	kKindStop = 3,
	kKindPivot = 4,
	kKindTurn = 5,
	kKindTransition = 6
};

enum MislTerrain
{
	kTerrainLevel = 0,
	kTerrainUphill = 1,
	kTerrainDownhill = 2
};

enum MislDir8
{
	kDirF = 0,
	kDirFL = 1,
	kDirFR = 2,
	kDirB = 3,
	kDirBL = 4,
	kDirBR = 5,
	kDirL = 6,
	kDirR = 7,
	kDirCount = 8
};

struct MislClipInfo
{
	std::string id;
	MislGait gait;
	MislClipKind kind;
	MislTerrain terrain;
	int dir8;               // 0..7 or -1 if omni/unspecified
	uint32_t localStart;    // first sample index in MislDatabase::samples
	uint32_t frameCount;
	float sampleRate;       // Hz (e.g. 30.0f or 60.0f)
	float duration;         // seconds
	float clipSpeed;        // authored horizontal speed in Skyrim units/sec
	float turnRadians;      // authored yaw delta
	bool loop;
	bool searchable;        // eligible for motion matching search
};

class MislDatabase
{
public:
	static constexpr int kCanonicalBones = 126;
	static constexpr int kFloatsPerBone = 10;
	static constexpr int kFeatureDim = 27;
	static constexpr int kOutputBones = 13;
	static constexpr int kAuxBones = 113;

	MislDatabase();
	~MislDatabase();

	bool Load(const char * mislPath, char * error, size_t errorCap);
	void Clear();

	bool IsLoaded() const { return m_loaded; }
	uint32_t ClipCount() const { return (uint32_t)m_clips.size(); }
	uint32_t SampleCount() const { return m_sampleCount; }
	float SampleRate() const { return m_sampleRate; }
	bool HasFeatures() const { return m_hasFeatures; }
	bool HasNorm() const { return m_hasNorm; }

	const std::vector<std::string> & BoneNames() const { return m_boneNames; }
	const std::vector<float> & BoneRest() const { return m_boneRest; }
	const std::vector<MislClipInfo> & Clips() const { return m_clips; }
	const MislClipInfo * GetClip(uint32_t clipIndex) const;
	int FindFallbackClip(MislGait gait, MislClipKind kind, int dir8) const;
	int FindTransitionClip(MislGait fromGait, MislGait toGait) const;

	// Normalized 27-float feature vector for a local sample index.
	const float * NormalizedFeature(uint32_t localSample) const;
	// Raw (unnormalized) 27-float feature vector for a local sample index.
	const float * RawFeature(uint32_t localSample) const;
	float YawRate(uint32_t localSample) const;
	uint8_t Flags(uint32_t localSample) const;
	float ContactLeft(uint32_t localSample) const;
	float ContactRight(uint32_t localSample) const;
	float GaitPhase(uint32_t localSample) const;

	const float * FeatureMean() const { return m_featMean; }
	const float * FeatureScale() const { return m_featScale; }
	float RootOmegaMean() const { return m_rootOmegaMean; }
	float RootOmegaScale() const { return m_rootOmegaScale; }

	// Decodes a single sample into 126 * 10 floats (pos[3], quat_xyzw[4], scale[3]).
	bool DecodePose(uint32_t localSample, float * outPose1260) const;

	// Interpolates between frameA and frameB (both local sample indices) with alpha in [0, 1].
	bool InterpolatePose(uint32_t frameA, uint32_t frameB, float alpha, float * outPose1260) const;

	// Maps a local sample index back to its owning clip index (-1 if invalid).
	int ClipForSample(uint32_t localSample) const;

private:
	bool m_loaded;
	bool m_hasFeatures;
	bool m_hasNorm;
	uint32_t m_sampleCount;
	float m_sampleRate;

	float m_featMean[kFeatureDim];
	float m_featScale[kFeatureDim];
	float m_rootOmegaMean;
	float m_rootOmegaScale;

	std::vector<std::string> m_boneNames;
	std::vector<float> m_boneRest;           // 126 * 10
	std::vector<int> m_canonicalSource;      // 126 -> source index
	std::vector<int> m_outputPos;            // 126 -> 0..12 or -1
	std::vector<int> m_auxPos;               // 126 -> 0..112 or -1
	std::vector<float> m_srcPos;             // 126 * 3
	std::vector<float> m_srcScale;           // 126 * 3

	std::vector<MislClipInfo> m_clips;
	std::vector<uint32_t> m_sampleToClip;    // m_sampleCount

	// Compact per-sample storage (only loaded ground clips)
	std::vector<uint8_t> m_outq;             // m_sampleCount * 104
	std::vector<float> m_outt;               // m_sampleCount * 39 (13 * 3)
	std::vector<uint8_t> m_auxq;             // m_sampleCount * 904
	std::vector<float> m_featNorm;           // m_sampleCount * 27
	std::vector<float> m_featRaw;            // m_sampleCount * 27
	std::vector<float> m_yawr;               // m_sampleCount
	std::vector<uint8_t> m_flags;            // m_sampleCount
	std::vector<float> m_contactL;           // m_sampleCount
	std::vector<float> m_contactR;           // m_sampleCount
	std::vector<float> m_phase;              // m_sampleCount
};
