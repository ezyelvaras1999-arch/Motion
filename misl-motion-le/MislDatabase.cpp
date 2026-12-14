#include "MislDatabase.h"
#include "CanonicalSkeleton.h"
#include "Log.h"
#include "external/nlohmann/json.hpp"

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>

namespace
{
	using Json = nlohmann::json;

	struct Section
	{
		char tag[5];
		uint64_t offset;
		uint64_t length;
	};

	uint32_t U32LE(const uint8_t * p)
	{
		return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	}

	uint64_t U64LE(const uint8_t * p)
	{
		uint64_t v = 0;
		for(int i = 7; i >= 0; --i) v = (v << 8) | p[i];
		return v;
	}

	bool ReadAt(HANDLE file, uint64_t offset, void * dst, DWORD bytes)
	{
		if(bytes == 0) return true;
		LARGE_INTEGER pos;
		pos.QuadPart = (LONGLONG)offset;
		if(!SetFilePointerEx(file, pos, NULL, FILE_BEGIN)) return false;
		DWORD got = 0;
		return ReadFile(file, dst, bytes, &got, NULL) && got == bytes;
	}

	void SetErr(char * err, size_t cap, const char * msg)
	{
		if(err && cap) _snprintf_s(err, cap, _TRUNCATE, "%s", msg ? msg : "unknown error");
	}

	void DecodeQuat16(const uint8_t * p, float * q)
	{
		for(int i = 0; i < 4; ++i)
		{
			const int16_t v = (int16_t)((uint16_t)p[i * 2] | ((uint16_t)p[i * 2 + 1] << 8));
			q[i] = (float)v / 32767.0f;
		}
		float n = sqrtf(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
		if(n > 1e-4f && n < 2.0f)
		{
			const float inv = 1.0f / n;
			q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
		}
		else
		{
			q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
		}
	}

	bool ContainsCI(const std::string & haystack, const char * needle)
	{
		if(!needle || !needle[0]) return false;
		const size_t nlen = strlen(needle);
		if(haystack.size() < nlen) return false;
		for(size_t i = 0; i <= haystack.size() - nlen; ++i)
		{
			if(_strnicmp(haystack.c_str() + i, needle, nlen) == 0) return true;
		}
		return false;
	}

	bool IsNonGroundClip(const Json & clip, const std::string & id)
	{
		static const char * excluded[] = {
			"vault", "mantle", "hurdle", "wall_", "climb", "airborne",
			"fall", "land", "slide", "crouch", "kneesout", "ledge"
		};
		for(size_t i = 0; i < sizeof(excluded) / sizeof(excluded[0]); ++i)
		{
			if(ContainsCI(id, excluded[i])) return true;
		}
		if(clip.contains("motion_mode") && clip["motion_mode"].is_string())
		{
			const std::string mode = clip["motion_mode"].get<std::string>();
			if(_stricmp(mode.c_str(), "ground") != 0 && _stricmp(mode.c_str(), "locomotion") != 0 && !mode.empty())
			{
				// Allow if usages has ground roles
				if(!ContainsCI(mode, "ground")) return true;
			}
		}
		if(clip.contains("family") && clip["family"].is_string())
		{
			const std::string fam = clip["family"].get<std::string>();
			if(!fam.empty() && _stricmp(fam.c_str(), "Unarmed") != 0 && _stricmp(fam.c_str(), "Neutral") != 0)
				return true;
		}
		return false;
	}

	bool EndsWithCI(const std::string & s, const char * suffix)
	{
		const size_t sl = s.size();
		const size_t nl = strlen(suffix);
		return sl >= nl && _stricmp(s.c_str() + sl - nl, suffix) == 0;
	}

	int ParseDir8(const std::string & id)
	{
		// Forward-curve clips like *_f_l_20 or *_f_r_20 are forward-leaning turns, NOT pure L/R strafes
		if(ContainsCI(id, "_f_l_") || ContainsCI(id, "_f_r_")) return kDirF;

		if(ContainsCI(id, "_fl_") || EndsWithCI(id, "_fl")) return kDirFL;
		if(ContainsCI(id, "_fr_") || EndsWithCI(id, "_fr")) return kDirFR;
		if(ContainsCI(id, "_bl_") || EndsWithCI(id, "_bl")) return kDirBL;
		if(ContainsCI(id, "_br_") || EndsWithCI(id, "_br")) return kDirBR;

		if(EndsWithCI(id, "_l") || EndsWithCI(id, "_ll") || ContainsCI(id, "_loop_l") || ContainsCI(id, "_ll_") || ContainsCI(id, "_lr_"))
			return kDirL;
		if(EndsWithCI(id, "_r") || EndsWithCI(id, "_rr") || ContainsCI(id, "_loop_r") || ContainsCI(id, "_rr_") || ContainsCI(id, "_rl_"))
			return kDirR;

		if(EndsWithCI(id, "_b") || ContainsCI(id, "_b_")) return kDirB;
		if(EndsWithCI(id, "_f") || ContainsCI(id, "_f_")) return kDirF;
		return -1;
	}

		bool IsSpecialtyErraticClip(const std::string & id)
	{
		static const char * erratic[] = {
			"hourglass", "diamond", "quad", "box_", "spin_", "reface",
			"circle_strafe", "shuffle", "stumble", "limp", "injured", "drunk"
		};
		for(size_t i = 0; i < sizeof(erratic) / sizeof(erratic[0]); ++i)
		{
			if(ContainsCI(id, erratic[i])) return true;
		}
		return false;
	}

void ClassifyClip(const Json & clip, const std::string & id, MislGait & gait, MislClipKind & kind, MislTerrain & terrain, int & dir8, bool & isLoop)
	{
		gait = kGaitRun;
		kind = kKindLoop;
		terrain = kTerrainLevel;
		dir8 = ParseDir8(id);
		isLoop = false;

		if(ContainsCI(id, "sprint")) gait = kGaitSprint;
		else if(ContainsCI(id, "walk")) gait = kGaitWalk;
		else if(ContainsCI(id, "run")) gait = kGaitRun;
		else if(ContainsCI(id, "idle") || ContainsCI(id, "turn")) gait = kGaitIdle;

		if(ContainsCI(id, "transition") || ContainsCI(id, "_to_"))
		{
			gait = kGaitTransition;
			kind = kKindTransition;
		}
		else if(ContainsCI(id, "_start") || ContainsCI(id, "start_")) kind = kKindStart;
		else if(ContainsCI(id, "_stop") || ContainsCI(id, "stop_")) kind = kKindStop;
		else if(ContainsCI(id, "pivot")) kind = kKindPivot;
		else if(ContainsCI(id, "_arc") || ContainsCI(id, "arc_") || ContainsCI(id, "turn") || ContainsCI(id, "spin_")) kind = kKindTurn;
		else if(ContainsCI(id, "_loop") || ContainsCI(id, "loop_")) { kind = kKindLoop; isLoop = true; }
		else if(ContainsCI(id, "idle")) { kind = kKindIdle; isLoop = true; }

		if(clip.contains("terrain") && clip["terrain"].is_string())
		{
			const std::string t = clip["terrain"].get<std::string>();
			if(_stricmp(t.c_str(), "uphill") == 0) terrain = kTerrainUphill;
			else if(_stricmp(t.c_str(), "downhill") == 0) terrain = kTerrainDownhill;
		}
		else
		{
			if(ContainsCI(id, "uphill") || ContainsCI(id, "_up_")) terrain = kTerrainUphill;
			else if(ContainsCI(id, "downhill") || ContainsCI(id, "_down_")) terrain = kTerrainDownhill;
		}

		if((kind == kKindLoop || kind == kKindIdle) && clip.contains("loop_range") && clip["loop_range"].is_array() && clip["loop_range"].size() == 2)
			isLoop = true;
	}
}

MislDatabase::MislDatabase()
	: m_loaded(false), m_hasFeatures(false), m_hasNorm(false),
	  m_sampleCount(0), m_sampleRate(30.0f),
	  m_rootOmegaMean(0.0f), m_rootOmegaScale(1.0f)
{
	for(int i = 0; i < kFeatureDim; ++i) { m_featMean[i] = 0.0f; m_featScale[i] = 1.0f; }
}

MislDatabase::~MislDatabase()
{
	Clear();
}

void MislDatabase::Clear()
{
	m_loaded = false;
	m_hasFeatures = false;
	m_hasNorm = false;
	m_sampleCount = 0;
	m_sampleRate = 30.0f;
	m_boneNames.clear();
	m_boneRest.clear();
	m_canonicalSource.clear();
	m_outputPos.clear();
	m_auxPos.clear();
	m_srcPos.clear();
	m_srcScale.clear();
	m_clips.clear();
	m_sampleToClip.clear();
	m_outq.clear();
	m_outt.clear();
	m_auxq.clear();
	m_featNorm.clear();
	m_featRaw.clear();
	m_yawr.clear();
	m_flags.clear();
	m_contactL.clear();
	m_contactR.clear();
	m_phase.clear();
}

bool MislDatabase::Load(const char * mislPath, char * error, size_t errorCap)
{
	Clear();
	if(error && errorCap) error[0] = 0;
	if(!mislPath || !mislPath[0]) { SetErr(error, errorCap, "invalid MISL path"); return false; }

	HANDLE file = CreateFileA(mislPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if(file == INVALID_HANDLE_VALUE) { SetErr(error, errorCap, "could not open MISL file"); return false; }

	LARGE_INTEGER fileSize;
	if(!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < 12)
	{
		CloseHandle(file); SetErr(error, errorCap, "MISL file too small"); return false;
	}
	const uint64_t totalBytes = (uint64_t)fileSize.QuadPart;

	uint8_t hdr[12] = {};
	if(!ReadAt(file, 0, hdr, 12) || memcmp(hdr, "MISL", 4) != 0 || U32LE(hdr + 4) != 1)
	{
		CloseHandle(file); SetErr(error, errorCap, "invalid MISL v1 header"); return false;
	}
	const uint32_t sectionCount = U32LE(hdr + 8);
	if(sectionCount == 0 || sectionCount > 64 || 12ULL + (uint64_t)sectionCount * 20ULL > totalBytes)
	{
		CloseHandle(file); SetErr(error, errorCap, "invalid MISL section directory"); return false;
	}

	std::vector<uint8_t> dirBytes((size_t)sectionCount * 20);
	if(!ReadAt(file, 12, dirBytes.data(), (DWORD)dirBytes.size()))
	{
		CloseHandle(file); SetErr(error, errorCap, "failed reading MISL directory"); return false;
	}

	Section meta = {}, head = {}, norm = {}, flag = {}, yawr = {}, feat = {}, outq = {}, outt = {}, auxq = {}, sigs = {};
	for(uint32_t i = 0; i < sectionCount; ++i)
	{
		const uint8_t * e = dirBytes.data() + (size_t)i * 20;
		Section s = {};
		memcpy(s.tag, e, 4); s.tag[4] = 0;
		s.offset = U64LE(e + 4);
		s.length = U64LE(e + 12);
		if(s.offset > totalBytes || s.length > totalBytes - s.offset)
		{
			CloseHandle(file); SetErr(error, errorCap, "MISL section out of bounds"); return false;
		}
		if(strcmp(s.tag, "META") == 0) meta = s;
		else if(strcmp(s.tag, "HEAD") == 0) head = s;
		else if(strcmp(s.tag, "NORM") == 0) norm = s;
		else if(strcmp(s.tag, "FLAG") == 0) flag = s;
		else if(strcmp(s.tag, "YAWR") == 0) yawr = s;
		else if(strcmp(s.tag, "FEAT") == 0) feat = s;
		else if(strcmp(s.tag, "OUTQ") == 0) outq = s;
		else if(strcmp(s.tag, "OUTT") == 0) outt = s;
		else if(strcmp(s.tag, "AUXQ") == 0) auxq = s;
		else if(strcmp(s.tag, "SIGS") == 0) sigs = s;
	}

	if(!meta.length || meta.length > 96ULL * 1024ULL * 1024ULL || !auxq.length || !outq.length || !outt.length)
	{
		CloseHandle(file); SetErr(error, errorCap, "MISL missing required META/OUTQ/OUTT/AUXQ sections"); return false;
	}

	const uint64_t globalSamples = outq.length / 104ULL;
	if(globalSamples < 2 || outq.length != globalSamples * 104ULL ||
		outt.length != globalSamples * 156ULL || auxq.length != globalSamples * 904ULL)
	{
		CloseHandle(file); SetErr(error, errorCap, "MISL pose section sizes mismatch"); return false;
	}

	// Read HEAD if available
	float headSampleRate = 0.0f;
	if(head.length >= 8)
	{
		uint8_t hb[8] = {};
		if(ReadAt(file, head.offset, hb, 8))
		{
			float dt = 0.0f;
			memcpy(&dt, hb + 4, 4);
			if(dt > 0.004f && dt < 0.25f)
				headSampleRate = 1.0f / dt;
		}
	}

	// Read NORM if available (224 bytes: 27 mean + 27 scale + 1 omegaMean + 1 omegaScale)
	if(norm.length >= 224)
	{
		uint8_t nb[224] = {};
		if(ReadAt(file, norm.offset, nb, 224))
		{
			memcpy(m_featMean, nb, 27 * 4);
			memcpy(m_featScale, nb + 108, 27 * 4);
			memcpy(&m_rootOmegaMean, nb + 216, 4);
			memcpy(&m_rootOmegaScale, nb + 220, 4);
			for(int i = 0; i < kFeatureDim; ++i)
			{
				if(!(m_featMean[i] == m_featMean[i]) || fabsf(m_featMean[i]) > 1e10f) m_featMean[i] = 0.0f;
				if(!(m_featScale[i] == m_featScale[i]) || m_featScale[i] < 1e-4f || m_featScale[i] > 1e10f) m_featScale[i] = 1.0f;
			}
			if(!(m_rootOmegaScale == m_rootOmegaScale) || m_rootOmegaScale < 1e-4f) m_rootOmegaScale = 1.0f;
			m_hasNorm = true;
		}
	}

	// Read META JSON
	std::vector<char> metaBytes((size_t)meta.length);
	if(!ReadAt(file, meta.offset, metaBytes.data(), (DWORD)meta.length))
	{
		CloseHandle(file); SetErr(error, errorCap, "failed reading META JSON"); return false;
	}

	try
	{
		const Json catalog = Json::parse(metaBytes.begin(), metaBytes.end());
		metaBytes.clear();
		metaBytes.shrink_to_fit();

		if(!catalog.contains("skeleton") || !catalog["skeleton"].contains("bones") || !catalog["clips"].is_array())
		{
			CloseHandle(file); SetErr(error, errorCap, "META missing skeleton or clips"); return false;
		}

		const Json & bones = catalog["skeleton"]["bones"];
		const std::vector<int> outputIndices = catalog["skeleton"]["output_indices"].get<std::vector<int> >();
		if(bones.size() != kCanonicalBones || outputIndices.size() != kOutputBones)
		{
			CloseHandle(file); SetErr(error, errorCap, "unsupported skeleton bone count"); return false;
		}

		m_outputPos.assign(kCanonicalBones, -1);
		m_auxPos.assign(kCanonicalBones, -1);
		m_canonicalSource.assign(kCanonicalBones, -1);
		m_srcPos.assign(kCanonicalBones * 3, 0.0f);
		m_srcScale.assign(kCanonicalBones * 3, 1.0f);

		for(size_t i = 0; i < outputIndices.size(); ++i)
		{
			const int idx = outputIndices[i];
			if(idx >= 0 && idx < kCanonicalBones) m_outputPos[idx] = (int)i;
		}
		int auxIdx = 0;
		for(int i = 0; i < kCanonicalBones; ++i)
		{
			if(m_outputPos[i] < 0) m_auxPos[i] = auxIdx++;
			const Json & pos = bones[(size_t)i]["position"];
			const Json & scl = bones[(size_t)i]["scale"];
			if(pos.is_array() && pos.size() == 3)
			{
				m_srcPos[i * 3 + 0] = pos[0].get<float>();
				m_srcPos[i * 3 + 1] = pos[1].get<float>();
				m_srcPos[i * 3 + 2] = pos[2].get<float>();
			}
			if(scl.is_array() && scl.size() == 3)
			{
				m_srcScale[i * 3 + 0] = scl[0].get<float>();
				m_srcScale[i * 3 + 1] = scl[1].get<float>();
				m_srcScale[i * 3 + 2] = scl[2].get<float>();
			}
		}
		if(auxIdx != kAuxBones)
		{
			CloseHandle(file); SetErr(error, errorCap, "auxiliary bone count mismatch"); return false;
		}

		std::vector<uint8_t> srcUsed(kCanonicalBones, 0);
		const size_t canonicalCount = fc::canonicalBoneNames.size();
		for(size_t b = 0; b < canonicalCount; ++b)
		{
			for(int s = 0; s < kCanonicalBones; ++s)
			{
				if(!srcUsed[s] && bones[(size_t)s].value("name", std::string()) == fc::canonicalBoneNames[b])
				{
					m_canonicalSource[b] = s;
					srcUsed[s] = 1;
					break;
				}
			}
		}
		for(size_t s = 0, outB = canonicalCount; s < kCanonicalBones && outB < kCanonicalBones; ++s)
		{
			if(!srcUsed[s]) { m_canonicalSource[outB++] = (int)s; srcUsed[s] = 1; }
		}

		m_boneNames.resize(kCanonicalBones);
		m_boneRest.assign(kCanonicalBones * kFloatsPerBone, 0.0f);
		for(int b = 0; b < kCanonicalBones; ++b)
		{
			const int s = m_canonicalSource[b];
			if(s < 0) { CloseHandle(file); SetErr(error, errorCap, "incomplete bone catalog"); return false; }
			m_boneNames[b] = bones[(size_t)s].value("name", std::string());
			float * rest = &m_boneRest[b * kFloatsPerBone];
			if((size_t)b < canonicalCount)
			{
				memcpy(rest, fc::canonicalBoneRest[b].data(), kFloatsPerBone * sizeof(float));
			}
			else
			{
				rest[0] = m_srcPos[s * 3 + 0];
				rest[1] = m_srcPos[s * 3 + 1];
				rest[2] = m_srcPos[s * 3 + 2];
				rest[6] = 1.0f;
				rest[7] = m_srcScale[s * 3 + 0];
				rest[8] = m_srcScale[s * 3 + 1];
				rest[9] = m_srcScale[s * 3 + 2];
			}
		}

		const bool hasFeatSec = (feat.length == globalSamples * 108ULL);
		const bool hasYawSec = (yawr.length == globalSamples * 4ULL);
		const bool hasFlagSec = (flag.length == globalSamples);
		m_hasFeatures = hasFeatSec;

		// Pass 1: select ground locomotion clips and count total samples to keep in RAM
		struct PendingClip
		{
			MislClipInfo info;
			uint32_t globalStart;
			uint64_t sigOffset;
			uint64_t sigLength;
		};
		std::vector<PendingClip> pending;
		uint64_t totalLocalSamples = 0;

		const Json & clipsJson = catalog["clips"];
		for(size_t i = 0; i < clipsJson.size(); ++i)
		{
			const Json & c = clipsJson[i];
			if(!c.is_object()) continue;
			const std::string id = c.value("id", std::string());
			if(id.empty() || IsNonGroundClip(c, id)) continue;

			if(!c.contains("frame_range") || !c["frame_range"].is_array() || c["frame_range"].size() != 2) continue;
			const int f0 = c["frame_range"][0].get<int>();
			const int f1 = c["frame_range"][1].get<int>();
			if(f0 < 0 || f1 <= f0 + 1 || (uint64_t)f1 > globalSamples) continue;

			const uint32_t count = (uint32_t)(f1 - f0);
			const double pbDur = c.value("playback_duration", 0.0);
			float rate = headSampleRate > 0.0f ? headSampleRate : 30.0f;
			if(headSampleRate <= 0.0f && pbDur > 0.01)
			{
				const float derived = (float)(count - 1) / (float)pbDur;
				if(derived >= 10.0f && derived <= 120.0f) rate = derived;
			}
			const float dur = (float)(count - 1) / rate;

			PendingClip pc;
			pc.info.id = id;
			ClassifyClip(c, id, pc.info.gait, pc.info.kind, pc.info.terrain, pc.info.dir8, pc.info.loop);
			pc.info.localStart = (uint32_t)totalLocalSamples;
			pc.info.frameCount = count;
			pc.info.sampleRate = rate;
			pc.info.duration = dur;
			pc.info.turnRadians = c.value("turn_radians", 0.0f);
			pc.info.searchable = (pc.info.kind != kKindStop) && !IsSpecialtyErraticClip(id);

			float speed = c.value("movedata_speed", 0.0f);
			if(speed <= 0.0f && c.contains("displacement_xy") && c["displacement_xy"].is_array() && c["displacement_xy"].size() >= 2 && dur > 0.01f)
			{
				const float dx = c["displacement_xy"][0].get<float>();
				const float dy = c["displacement_xy"][1].get<float>();
				speed = sqrtf(dx * dx + dy * dy) / dur;
			}
			if(speed <= 0.0f)
			{
				if(pc.info.gait == kGaitWalk) speed = 95.0f;
				else if(pc.info.gait == kGaitRun) speed = 350.0f;
				else if(pc.info.gait == kGaitSprint) speed = 500.0f;
				else speed = 0.0f;
			}
			pc.info.clipSpeed = speed;
			pc.globalStart = (uint32_t)f0;
			pc.sigOffset = 0;
			pc.sigLength = 0;
			if(sigs.length && c.contains("signal_range") && c["signal_range"].is_array() && c["signal_range"].size() == 2)
			{
				const uint64_t so = c["signal_range"][0].get<uint64_t>();
				const uint64_t sl = c["signal_range"][1].get<uint64_t>();
				if(sl > 0 && so <= sigs.length && sl <= sigs.length - so && sl <= 4ULL * 1024ULL * 1024ULL)
				{
					pc.sigOffset = so;
					pc.sigLength = sl;
				}
			}

			totalLocalSamples += count;
			pending.push_back(pc);
		}

		if(pending.empty() || totalLocalSamples == 0)
		{
			CloseHandle(file); SetErr(error, errorCap, "no ground locomotion clips found in MISL"); return false;
		}

		// Allocate compact buffers
		m_sampleCount = (uint32_t)totalLocalSamples;
		m_sampleRate = headSampleRate > 0.0f ? headSampleRate : pending[0].info.sampleRate;
		m_outq.resize((size_t)m_sampleCount * 104);
		m_outt.resize((size_t)m_sampleCount * 39);
		m_auxq.resize((size_t)m_sampleCount * 904);
		m_sampleToClip.resize(m_sampleCount);
		m_contactL.assign(m_sampleCount, 1.0f);
		m_contactR.assign(m_sampleCount, 1.0f);
		m_phase.assign(m_sampleCount, 0.0f);
		if(hasFeatSec)
		{
			m_featRaw.resize((size_t)m_sampleCount * kFeatureDim);
			m_featNorm.resize((size_t)m_sampleCount * kFeatureDim);
		}
		if(hasYawSec) m_yawr.resize(m_sampleCount);
		if(hasFlagSec) m_flags.resize(m_sampleCount);

		m_clips.reserve(pending.size());
		for(size_t ci = 0; ci < pending.size(); ++ci)
		{
			const PendingClip & pc = pending[ci];
			const uint32_t ls = pc.info.localStart;
			const uint32_t gs = pc.globalStart;
			const uint32_t n = pc.info.frameCount;

			if(!ReadAt(file, outq.offset + (uint64_t)gs * 104ULL, &m_outq[(size_t)ls * 104], n * 104) ||
				!ReadAt(file, outt.offset + (uint64_t)gs * 156ULL, &m_outt[(size_t)ls * 39], n * 156) ||
				!ReadAt(file, auxq.offset + (uint64_t)gs * 904ULL, &m_auxq[(size_t)ls * 904], n * 904))
			{
				CloseHandle(file); Clear(); SetErr(error, errorCap, "failed reading pose sections"); return false;
			}
			if(hasFeatSec)
			{
				if(!ReadAt(file, feat.offset + (uint64_t)gs * 108ULL, &m_featRaw[(size_t)ls * kFeatureDim], n * 108))
				{
					CloseHandle(file); Clear(); SetErr(error, errorCap, "failed reading FEAT section"); return false;
				}
			}
			if(hasYawSec)
			{
				ReadAt(file, yawr.offset + (uint64_t)gs * 4ULL, &m_yawr[ls], n * 4);
			}
			if(hasFlagSec)
			{
				ReadAt(file, flag.offset + (uint64_t)gs, &m_flags[ls], n);
			}
			if(pc.sigLength > 0)
			{
				std::vector<char> sbuf((size_t)pc.sigLength);
				if(ReadAt(file, sigs.offset + pc.sigOffset, sbuf.data(), (DWORD)pc.sigLength))
				{
					try
					{
						const Json sigJson = Json::parse(sbuf.begin(), sbuf.end());
						if(sigJson.contains("contacts") && sigJson["contacts"].is_array() && sigJson["contacts"].size() >= n)
						{
							for(uint32_t f = 0; f < n; ++f)
							{
								const Json & pair = sigJson["contacts"][f];
								if(pair.is_array() && pair.size() >= 2)
								{
									m_contactL[ls + f] = pair[0].is_number() ? pair[0].get<float>() : 1.0f;
									m_contactR[ls + f] = pair[1].is_number() ? pair[1].get<float>() : 1.0f;
								}
							}
						}
						if(sigJson.contains("draw_curves") && sigJson["draw_curves"].is_object() &&
							sigJson["draw_curves"].contains("phase") && sigJson["draw_curves"]["phase"].is_array() &&
							sigJson["draw_curves"]["phase"].size() >= n)
						{
							for(uint32_t f = 0; f < n; ++f)
							{
								const Json & pv = sigJson["draw_curves"]["phase"][f];
								m_phase[ls + f] = pv.is_number() ? pv.get<float>() : 0.0f;
							}
						}
					}
					catch(...) {}
				}
			}

			for(uint32_t f = 0; f < n; ++f)
				m_sampleToClip[ls + f] = (uint32_t)ci;

			m_clips.push_back(pc.info);
		}

		// Compute normalization if NORM section was absent
		if(hasFeatSec && !m_hasNorm)
		{
			double sum[kFeatureDim] = {}, sumSq[kFeatureDim] = {};
			for(uint32_t s = 0; s < m_sampleCount; ++s)
			{
				const float * r = &m_featRaw[(size_t)s * kFeatureDim];
				for(int k = 0; k < kFeatureDim; ++k)
				{
					const float v = (r[k] == r[k] && fabsf(r[k]) < 1e10f) ? r[k] : 0.0f;
					sum[k] += v;
					sumSq[k] += (double)v * v;
				}
			}
			for(int k = 0; k < kFeatureDim; ++k)
			{
				const double mean = sum[k] / (double)m_sampleCount;
				const double var = sumSq[k] / (double)m_sampleCount - mean * mean;
				m_featMean[k] = (float)mean;
				m_featScale[k] = 1.0f / (float)sqrt(var > 1e-6 ? var : 1e-6);
			}
		}

		// Normalize all FEAT rows (NORM stores invScale = 1 / stddev)
		if(hasFeatSec)
		{
			for(uint32_t s = 0; s < m_sampleCount; ++s)
			{
				const float * src = &m_featRaw[(size_t)s * kFeatureDim];
				float * dst = &m_featNorm[(size_t)s * kFeatureDim];
				for(int k = 0; k < kFeatureDim; ++k)
				{
					const float v = (src[k] == src[k] && fabsf(src[k]) < 1e10f) ? src[k] : m_featMean[k];
					dst[k] = (v - m_featMean[k]) * m_featScale[k];
				}
			}
		}

		CloseHandle(file);
		m_loaded = true;
		_MESSAGE("MislDatabase: loaded %u ground clips (%u samples, %.2f Hz, feat=%s, norm=%s, mem=%.1f MB)",
			(unsigned)m_clips.size(), m_sampleCount, m_sampleRate,
			m_hasFeatures ? "yes" : "no", m_hasNorm ? "yes" : "no",
			(double)(m_outq.size() + m_outt.size() * 4 + m_auxq.size() + m_featNorm.size() * 4 + m_featRaw.size() * 4) / (1024.0 * 1024.0));
		if(m_hasFeatures)
		{
			_MESSAGE("MislDatabase FEAT NORM posMean=(%.3f,%.3f,%.3f,%.3f,%.3f,%.3f) posScale=(%.3f,%.3f,%.3f,%.3f,%.3f,%.3f)",
				m_featMean[0], m_featMean[1], m_featMean[2], m_featMean[3], m_featMean[4], m_featMean[5],
				m_featScale[0], m_featScale[1], m_featScale[2], m_featScale[3], m_featScale[4], m_featScale[5]);
			_MESSAGE("MislDatabase FEAT NORM dirMean=(%.3f,%.3f,%.3f,%.3f,%.3f,%.3f) dirScale=(%.3f,%.3f,%.3f,%.3f,%.3f,%.3f)",
				m_featMean[6], m_featMean[7], m_featMean[8], m_featMean[9], m_featMean[10], m_featMean[11],
				m_featScale[6], m_featScale[7], m_featScale[8], m_featScale[9], m_featScale[10], m_featScale[11]);
		}
		return true;
	}
	catch(const std::exception & e)
	{
		CloseHandle(file); Clear(); SetErr(error, errorCap, e.what()); return false;
	}
	catch(...)
	{
		CloseHandle(file); Clear(); SetErr(error, errorCap, "MISL database load exception"); return false;
	}
}

const MislClipInfo * MislDatabase::GetClip(uint32_t clipIndex) const
{
	if(clipIndex >= m_clips.size()) return NULL;
	return &m_clips[clipIndex];
}

int MislDatabase::FindFallbackClip(MislGait gait, MislClipKind kind, int dir8) const
{
	int bestIdx = -1;
	int bestScore = -9999;
	for(size_t i = 0; i < m_clips.size(); ++i)
	{
		const MislClipInfo & c = m_clips[i];
		if(c.gait != gait || c.kind != kind) continue;
		if(kind != kKindStop && !c.searchable) continue;
		int sc = 0;
		if(c.dir8 == dir8) sc += 1000;
		else if(c.dir8 == kDirF) sc += 100;
		if(c.terrain == kTerrainLevel) sc += 200;
		if(ContainsCI(c.id, "neutral")) sc += 50;
		if(ContainsCI(c.id, "relaxed")) sc -= 20;
		if(ContainsCI(c.id, "slope")) sc -= 50;
		if(ContainsCI(c.id, "_arc") || ContainsCI(c.id, "arc_") || ContainsCI(c.id, "pivot") || ContainsCI(c.id, "turn")) sc -= 2000;
		if(ContainsCI(c.id, "box")) sc -= 500;
		if(ContainsCI(c.id, "_loop")) sc += 400;
		if(ContainsCI(c.id, "_lfoot")) sc += 10;
		if(dir8 == kDirL && (ContainsCI(c.id, "_ll_") || EndsWithCI(c.id, "_ll"))) sc += 300;
		if(dir8 == kDirR && (ContainsCI(c.id, "_rr_") || EndsWithCI(c.id, "_rr"))) sc += 300;
		if(ContainsCI(c.id, "_20") || ContainsCI(c.id, "_45") || ContainsCI(c.id, "_90")) sc -= 150;
		if(EndsWithCI(c.id, "_f") || EndsWithCI(c.id, "_fl") || EndsWithCI(c.id, "_fr") ||
		   EndsWithCI(c.id, "_l") || EndsWithCI(c.id, "_r") || EndsWithCI(c.id, "_ll") || EndsWithCI(c.id, "_rr") ||
		   EndsWithCI(c.id, "_b") || EndsWithCI(c.id, "_bl") || EndsWithCI(c.id, "_br")) sc += 250;
		if(c.loop) sc += 30;
		if(sc > bestScore) { bestScore = sc; bestIdx = (int)i; }
	}
	return bestIdx;
}

int MislDatabase::FindTransitionClip(MislGait fromGait, MislGait toGait) const
{
	const char * token = NULL;
	if(fromGait == kGaitWalk && toGait == kGaitRun) token = "walk_to_run";
	else if(fromGait == kGaitRun && toGait == kGaitSprint) token = "run_to_sprint";
	else if(fromGait == kGaitSprint && toGait == kGaitRun) token = "sprint_to_run";
	else if(fromGait == kGaitRun && toGait == kGaitWalk) token = "run_to_walk";
	else if(fromGait == kGaitWalk && toGait == kGaitSprint) token = "walk_to_sprint";
	else if(fromGait == kGaitSprint && toGait == kGaitWalk) token = "sprint_to_walk";
	if(!token) return -1;

	int bestIdx = -1;
	int bestScore = -9999;
	for(size_t i = 0; i < m_clips.size(); ++i)
	{
		const MislClipInfo & c = m_clips[i];
		if(!c.searchable || c.kind != kKindTransition) continue;
		if(!ContainsCI(c.id, token)) continue;
		int sc = 0;
		if(c.terrain == kTerrainLevel) sc += 50;
		if(ContainsCI(c.id, "neutral")) sc += 100;
		if(ContainsCI(c.id, "relaxed")) sc -= 20;
		if(ContainsCI(c.id, "_lfoot")) sc += 10;
		if(sc > bestScore) { bestScore = sc; bestIdx = (int)i; }
	}
	return bestIdx;
}

const float * MislDatabase::NormalizedFeature(uint32_t localSample) const
{
	if(!m_hasFeatures || localSample >= m_sampleCount) return NULL;
	return &m_featNorm[(size_t)localSample * kFeatureDim];
}

const float * MislDatabase::RawFeature(uint32_t localSample) const
{
	if(!m_hasFeatures || localSample >= m_sampleCount) return NULL;
	return &m_featRaw[(size_t)localSample * kFeatureDim];
}

float MislDatabase::YawRate(uint32_t localSample) const
{
	return localSample < m_yawr.size() ? m_yawr[localSample] : 0.0f;
}

uint8_t MislDatabase::Flags(uint32_t localSample) const
{
	return localSample < m_flags.size() ? m_flags[localSample] : 0;
}

float MislDatabase::ContactLeft(uint32_t localSample) const
{
	return localSample < m_contactL.size() ? m_contactL[localSample] : 1.0f;
}

float MislDatabase::ContactRight(uint32_t localSample) const
{
	return localSample < m_contactR.size() ? m_contactR[localSample] : 1.0f;
}

float MislDatabase::GaitPhase(uint32_t localSample) const
{
	return localSample < m_phase.size() ? m_phase[localSample] : 0.0f;
}

int MislDatabase::ClipForSample(uint32_t localSample) const
{
	if(localSample >= m_sampleToClip.size()) return -1;
	return (int)m_sampleToClip[localSample];
}

bool MislDatabase::DecodePose(uint32_t localSample, float * outPose1260) const
{
	if(!m_loaded || localSample >= m_sampleCount || !outPose1260) return false;
	const uint8_t * oq = &m_outq[(size_t)localSample * 104];
	const float * ot = &m_outt[(size_t)localSample * 39];
	const uint8_t * aq = &m_auxq[(size_t)localSample * 904];

	for(int b = 0; b < kCanonicalBones; ++b)
	{
		const int src = m_canonicalSource[b];
		float * dst = outPose1260 + b * kFloatsPerBone;
		const int op = m_outputPos[src];
		if(op >= 0)
		{
			dst[0] = ot[op * 3 + 0];
			dst[1] = ot[op * 3 + 1];
			dst[2] = ot[op * 3 + 2];
			DecodeQuat16(oq + op * 8, dst + 3);
		}
		else
		{
			const int ap = m_auxPos[src];
			dst[0] = m_srcPos[src * 3 + 0];
			dst[1] = m_srcPos[src * 3 + 1];
			dst[2] = m_srcPos[src * 3 + 2];
			DecodeQuat16(aq + ap * 8, dst + 3);
		}
		dst[7] = m_srcScale[src * 3 + 0];
		dst[8] = m_srcScale[src * 3 + 1];
		dst[9] = m_srcScale[src * 3 + 2];
	}
	return true;
}

bool MislDatabase::InterpolatePose(uint32_t frameA, uint32_t frameB, float alpha, float * outPose1260) const
{
	if(alpha <= 0.0001f || frameA == frameB) return DecodePose(frameA, outPose1260);
	if(alpha >= 0.9999f) return DecodePose(frameB, outPose1260);

	float poseA[kCanonicalBones * kFloatsPerBone];
	float poseB[kCanonicalBones * kFloatsPerBone];
	if(!DecodePose(frameA, poseA) || !DecodePose(frameB, poseB)) return false;

	for(int b = 0; b < kCanonicalBones; ++b)
	{
		const int at = b * kFloatsPerBone;
		for(int k = 0; k < 3; ++k)
			outPose1260[at + k] = poseA[at + k] + (poseB[at + k] - poseA[at + k]) * alpha;

		float dot = 0.0f;
		for(int k = 0; k < 4; ++k) dot += poseA[at + 3 + k] * poseB[at + 3 + k];
		const float sign = (dot < 0.0f) ? -1.0f : 1.0f;
		float norm = 0.0f;
		for(int k = 0; k < 4; ++k)
		{
			const float q = poseA[at + 3 + k] + (sign * poseB[at + 3 + k] - poseA[at + 3 + k]) * alpha;
			outPose1260[at + 3 + k] = q;
			norm += q * q;
		}
		norm = sqrtf(norm);
		if(norm > 1e-5f)
		{
			const float inv = 1.0f / norm;
			for(int k = 0; k < 4; ++k) outPose1260[at + 3 + k] *= inv;
		}
		else
		{
			outPose1260[at + 3] = 0.0f; outPose1260[at + 4] = 0.0f;
			outPose1260[at + 5] = 0.0f; outPose1260[at + 6] = 1.0f;
		}

		for(int k = 7; k < 10; ++k)
			outPose1260[at + k] = poseA[at + k] + (poseB[at + k] - poseA[at + k]) * alpha;
	}
	return true;
}
