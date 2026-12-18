// FreeClimb LE - wall climbing for Skyrim Legendary Edition.
// Copyright (c) 2026 Ezyel. Port of FreeClimb by Epsilona (Copyright (c) 2026 Epsilona), used with the author's permission.
// SPDX-License-Identifier: GPL-3.0-only
//
// This program is free software: you can redistribute it and/or modify it under the terms of the GNU General
// Public License, version 3, as published by the Free Software Foundation. It is distributed WITHOUT ANY
// WARRANTY; see the LICENSE file. Modified from the original FreeClimb: ported to Skyrim LE / SKSE 1.7.3 (2026).
// SceneHooks.cpp - passo 8. Ver SceneHooks.h.
//
// Posicoes e numero de argumentos (confirmados no despejo de funcoes do passo 7):
//   0x29 passagem "para baixo"      2 args    0x2A passagem "selecionada"  2 args
//   0x2B passagem "rigida"          2 args    0x2E so transformacao        1 arg
//   0x2D dados do mundo             1 arg
// Convencao: thiscall (this em ECX), a funcao chamada limpa a pilha ("ret N").

#include <math.h>
#include <string.h>
#include <windows.h>

#include "common/IDebugLog.h"
#include "CanonicalSkeleton.h"
#include "SceneHooks.h"

namespace
{
	enum Table { kNiNode, kBSFadeNode, kFlatTree, kNiAVObject, kTables };
	enum Kind  { kDownward, kSelected, kRigid, kTransform, kWorld, kKinds };

	const unsigned	kVtable[kTables]	= { 0x011171A4, 0x0114D988, 0x011186A4, 0x011172B4 };
	const char *	kTableName[kTables]	= { "NiNode", "BSFadeNode", "BSFlattenedBoneTree", "NiAVObject" };
	const unsigned	kSlot[kKinds]		= { 0x29, 0x2A, 0x2B, 0x2E, 0x2D };
	const char *	kKindName[kKinds]	= { "downward(0x29)", "selected(0x2A)", "rigid(0x2B)", "transform(0x2E)", "world(0x2D)" };

	// So conta o esqueleto do jogador (a raiz e a tabela achatada, em separado):
	// contar todas as chamadas do jogo custava ~300 mil operacoes atomicas por segundo.
	volatile LONG		g_rootCalls[kKinds];
	volatile LONG		g_flatCalls[kKinds];
	volatile unsigned	g_playerRoot = 0, g_playerFlat = 0;
	volatile DWORD		g_threads[8];
	volatile LONG		g_threadCount = 0;
	DWORD				g_loadThread = 0;

	void NoteThread()
	{
		const DWORD id = GetCurrentThreadId();
		const LONG known = g_threadCount < 8 ? g_threadCount : 8;
		for(LONG i = 0; i < known; ++i)
			if(g_threads[i] == id) return;

		const LONG slot = InterlockedIncrement(&g_threadCount) - 1;
		if(slot < 8) g_threads[slot] = id;
	}

	inline void Count(int kind, void * self)
	{
		const unsigned s = (unsigned)self;
		if(s == g_playerFlat && s)		{ InterlockedIncrement(&g_flatCalls[kind]); NoteThread(); }
		else if(s == g_playerRoot && s)	{ InterlockedIncrement(&g_rootCalls[kind]); NoteThread(); }
	}

	// =============================================================================================
	// PASSO 25 - MOTOR DE POSE
	//
	// Como o FreeClimb original (SE) faz: a pose e escrita nas transformacoes LOCAIS dos ossos ANTES de o
	// motor correr cada passagem de atualizacao do esqueleto, e e o proprio motor que propaga o resultado
	// (nos, tabela achatada, pele, camara, armas...). Assim o corpo "obedece" aos ossos, em vez de se
	// repintar so a tabela achatada depois de o motor ter acabado (modo antigo, PoseMode=0).
	//
	// Onde esta o local de um osso: se a entrada achatada tem no (+0x70), o motor anima o NO (local em +0x20,
	// +0x44, +0x50); senao, a propria entrada (local em +0x00, +0x24, +0x30).
	// =============================================================================================
	SceneTickCallback	g_tickCb = NULL;
	volatile LONG		g_inPose = 0;
	volatile LONG		g_boneCount = 0;
	char				g_boneNames[kSceneMaxBones][128];
	int					g_boneEntry[kSceneMaxBones];
	unsigned			g_boneNode[kSceneMaxBones];				// o no de cada osso no momento da ligacao (0 = so entrada)
	float				g_rest[kSceneMaxBones * 10];
	volatile LONG		g_restReady = 0;

	int					g_poseMode = 1;				// 1 = locais antes da passagem (novo); 0 = mundo depois da passagem (antigo)
	float				g_entryBlend = 0.14f, g_exitBlend = 0.22f;

	// pedido do jogo (escrito por SceneHooksSetPose) e a pose final deste quadro
	volatile LONG		g_reqActive = 0;
	float				g_reqPose[kSceneMaxBones * 10];
	int					g_reqKey = 0;
	float				g_reqBlend = 0.15f;
	bool				g_reqDiscontinuity = false;
	float				g_inertialHalfLife = 0.12f;
	float				g_leanPitch = 0.0f, g_leanRoll = 0.0f, g_bodyYawOffset = 0.0f;
	float				g_footComDrop = 0.0f, g_anklePitchBias = 0.0f, g_footCompression = 0.0f, g_groundSpeedRatio = 0.0f;
	float				g_fkComCorrZ = 0.0f, g_diagComSpineYawDeg = 0.0f;
	int					g_curKey = -1;
	bool				g_haveOut = false;
	float				g_out[kSceneMaxBones * 10];
	float				g_inRotOff[kSceneMaxBones][3];
	float				g_inRotVel[kSceneMaxBones][3];
	float				g_inComPosOff[3];
	float				g_inComPosVel[3];
	float				g_weightRaw = 0.0f;
	volatile LONG		g_frameActive = 0;
	float				g_frameWeight = 0.0f;
	float			g_folOut[kSceneMaxBones * 10];
	float			g_folWeight = 0.0f;
	volatile LONG	g_folFrame = 0;
	LARGE_INTEGER		g_qpcFreq, g_qpcLast;
	bool				g_qpcReady = false;
	volatile LONG		g_fault = 0;
	volatile LONG		g_retargetProbeLogged = 0;

	struct Tr { float r[9]; float t[3]; float s; };		// NiTransform: rotacao 3x3 (linhas), translacao, escala

	// o que foi escrito por ultimo em cada osso e o que o motor tinha antes (para nao misturar a nossa propria escrita)
	Tr					g_written[kSceneMaxBones], g_native[kSceneMaxBones];
	bool				g_writtenValid[kSceneMaxBones];

	// estatisticas por tipo de passagem (para o log)
	volatile LONG		g_passApplied[kKinds];
	volatile LONG		g_passOverwritten[kKinds];
	volatile LONG		g_framesPosed = 0;
	DWORD				g_lastStatLog = 0;
	DWORD				g_lastPassDiag = 0;

	bool ReadableMem(unsigned address, unsigned size)
	{
		if(address < 0x10000 || address + size < address) return false;
		unsigned p = address;
		const unsigned end = address + size;
		while(p < end)
		{
			MEMORY_BASIC_INFORMATION mbi;
			if(!VirtualQuery((LPCVOID)p, &mbi, sizeof(mbi))) return false;
			if(mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
			const unsigned regionEnd = (unsigned)mbi.BaseAddress + (unsigned)mbi.RegionSize;
			if(regionEnd <= p) return false;
			p = regionEnd;
		}
		return true;
	}

	bool FlatArray(unsigned flat, unsigned * entries, unsigned * count)
	{
		if(!ReadableMem(flat + 0xB8, 12)) return false;
		*count = *(const unsigned *)(flat + 0xB8);
		*entries = *(const unsigned *)(flat + 0xC0);
		return *entries && *count > 0 && *count <= 1024;
	}

	// como o jogo multiplica transformacoes: R = Rp*Rl ; T = Tp + sp*(Rp*Tl) ; S = sp*sl
	void Mul(const Tr & p, const Tr & l, Tr * out)
	{
		for(int i = 0; i < 3; ++i)
			for(int j = 0; j < 3; ++j)
				out->r[i * 3 + j] = p.r[i * 3 + 0] * l.r[0 * 3 + j] + p.r[i * 3 + 1] * l.r[1 * 3 + j] + p.r[i * 3 + 2] * l.r[2 * 3 + j];
		for(int i = 0; i < 3; ++i)
			out->t[i] = p.t[i] + p.s * (p.r[i * 3 + 0] * l.t[0] + p.r[i * 3 + 1] * l.t[1] + p.r[i * 3 + 2] * l.t[2]);
		out->s = p.s * l.s;
	}

	// inversa de uma transformacao: R' = R^T, s' = 1/s, t' = -s' * R' * t
	void Inv(const Tr & a, Tr * out)
	{
		for(int i = 0; i < 3; ++i)
			for(int j = 0; j < 3; ++j)
				out->r[i * 3 + j] = a.r[j * 3 + i];
		out->s = 1.0f / a.s;
		for(int i = 0; i < 3; ++i)
			out->t[i] = -out->s * (out->r[i * 3 + 0] * a.t[0] + out->r[i * 3 + 1] * a.t[1] + out->r[i * 3 + 2] * a.t[2]);
	}

	// ---- quaternios (x y z w); a matriz tem as COLUNAS como os eixos rodados (convencao do jogo)
	void FromQuat(const float * q, float * r)
	{
		const float x = q[0], y = q[1], z = q[2], w = q[3];
		r[0] = 1 - 2 * (y * y + z * z);	r[1] = 2 * (x * y - z * w);		r[2] = 2 * (x * z + y * w);
		r[3] = 2 * (x * y + z * w);		r[4] = 1 - 2 * (x * x + z * z);	r[5] = 2 * (y * z - x * w);
		r[6] = 2 * (x * z - y * w);		r[7] = 2 * (y * z + x * w);		r[8] = 1 - 2 * (x * x + y * y);
	}

	void ToQuat(const float * r, float * q)
	{
		const float trace = r[0] + r[4] + r[8];
		if(trace > 0.0f)
		{
			const float s = sqrtf(trace + 1.0f) * 2.0f;
			q[3] = 0.25f * s; q[0] = (r[7] - r[5]) / s; q[1] = (r[2] - r[6]) / s; q[2] = (r[3] - r[1]) / s;
		}
		else if(r[0] > r[4] && r[0] > r[8])
		{
			const float s = sqrtf(1.0f + r[0] - r[4] - r[8]) * 2.0f;
			q[3] = (r[7] - r[5]) / s; q[0] = 0.25f * s; q[1] = (r[1] + r[3]) / s; q[2] = (r[2] + r[6]) / s;
		}
		else if(r[4] > r[8])
		{
			const float s = sqrtf(1.0f + r[4] - r[0] - r[8]) * 2.0f;
			q[3] = (r[2] - r[6]) / s; q[0] = (r[1] + r[3]) / s; q[1] = 0.25f * s; q[2] = (r[5] + r[7]) / s;
		}
		else
		{
			const float s = sqrtf(1.0f + r[8] - r[0] - r[4]) * 2.0f;
			q[3] = (r[3] - r[1]) / s; q[0] = (r[2] + r[6]) / s; q[1] = (r[5] + r[7]) / s; q[2] = 0.25f * s;
		}
		const float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		if(n > 1e-6f) { q[0] /= n; q[1] /= n; q[2] /= n; q[3] /= n; } else { q[0] = q[1] = q[2] = 0; q[3] = 1; }
	}

	void QMul(const float * a, const float * b, float * o)
	{
		o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
		o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
		o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
		o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
	}

	void QRotate(const float * q, const float * v, float * o)
	{
		const float ax = q[0], ay = q[1], az = q[2], w = q[3];
		const float tx = 2 * (ay * v[2] - az * v[1]), ty = 2 * (az * v[0] - ax * v[2]), tz = 2 * (ax * v[1] - ay * v[0]);
		o[0] = v[0] + tx * w + (ay * tz - az * ty);
		o[1] = v[1] + ty * w + (az * tx - ax * tz);
		o[2] = v[2] + tz * w + (ax * ty - ay * tx);
	}

	void QSlerp(const float * a, const float * b, float t, float * o)
	{
		float bb[4] = { b[0], b[1], b[2], b[3] };
		float d = a[0] * bb[0] + a[1] * bb[1] + a[2] * bb[2] + a[3] * bb[3];
		if(d < 0.0f) { bb[0] = -bb[0]; bb[1] = -bb[1]; bb[2] = -bb[2]; bb[3] = -bb[3]; d = -d; }
		float u = 1.0f - t, v = t;
		if(d < 0.9995f)
		{
			const float angle = acosf(d > 1.0f ? 1.0f : d), sn = sinf(angle);
			u = sinf((1.0f - t) * angle) / sn; v = sinf(t * angle) / sn;
		}
		o[0] = a[0] * u + bb[0] * v; o[1] = a[1] * u + bb[1] * v; o[2] = a[2] * u + bb[2] * v; o[3] = a[3] * u + bb[3] * v;
		const float n = sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3]);
		if(n > 1e-6f) { o[0] /= n; o[1] /= n; o[2] /= n; o[3] /= n; } else { o[0] = o[1] = o[2] = 0; o[3] = 1; }
	}

	float Ease(float t) { if(t < 0) t = 0; if(t > 1) t = 1; return t * t * (3.0f - 2.0f * t); }

	bool FinitePose(const float * p)
	{
		for(int i = 0; i < g_boneCount * 10; ++i) if(!(p[i] == p[i]) || p[i] > 1e6f || p[i] < -1e6f) return false;
		return true;
	}

	void LogPassDiagnostic(const char * result, int kind, unsigned flat, unsigned entries, unsigned count)
	{
		const DWORD now = GetTickCount();
		if(now - g_lastPassDiag < 1000) return;
		g_lastPassDiag = now;
		const bool requested = InterlockedCompareExchange(&g_reqActive, 0, 0) != 0;
		const int finite = requested ? (FinitePose(g_reqPose) ? 1 : 0) : -1;
		const char * kindName = (kind >= 0 && kind < kKinds) ? kKindName[kind] : "unknown";
		_MESSAGE("pose pass: %s mode=%d kind=%s flat=%08X request=%d finite=%d frame=%d rest=%d fault=%d entries=%08X count=%u",
			result, g_poseMode, kindName, flat, requested ? 1 : 0, finite,
			InterlockedCompareExchange(&g_frameActive, 0, 0), InterlockedCompareExchange(&g_restReady, 0, 0),
			InterlockedCompareExchange(&g_fault, 0, 0), entries, count);
	}

	void QuatToAxisAngle(const float * qIn, float * outAxisAngle)
	{
		float q[4] = { qIn[0], qIn[1], qIn[2], qIn[3] };
		if(q[3] < 0.0f) { q[0] = -q[0]; q[1] = -q[1]; q[2] = -q[2]; q[3] = -q[3]; }
		const float sinHalf = sqrtf(q[0]*q[0] + q[1]*q[1] + q[2]*q[2]);
		if(sinHalf < 1e-5f) { outAxisAngle[0] = outAxisAngle[1] = outAxisAngle[2] = 0.0f; return; }
		const float angle = 2.0f * atan2f(sinHalf, q[3] > 1.0f ? 1.0f : q[3]);
		const float s = angle / sinHalf;
		outAxisAngle[0] = q[0] * s;
		outAxisAngle[1] = q[1] * s;
		outAxisAngle[2] = q[2] * s;
	}

	void AxisAngleToQuat(const float * aa, float * q)
	{
		const float angle = sqrtf(aa[0]*aa[0] + aa[1]*aa[1] + aa[2]*aa[2]);
		if(angle < 1e-5f) { q[0] = q[1] = q[2] = 0.0f; q[3] = 1.0f; return; }
		const float half = 0.5f * angle;
		const float s = sinf(half) / angle;
		q[0] = aa[0] * s;
		q[1] = aa[1] * s;
		q[2] = aa[2] * s;
		q[3] = cosf(half);
	}

	void EulerYXZToQuat(float pitchX, float rollY, float yawZ, float * qOut)
	{
		const float hx = 0.5f * pitchX, hy = 0.5f * rollY, hz = 0.5f * yawZ;
		const float sx = sinf(hx), cx = cosf(hx);
		const float sy = sinf(hy), cy = cosf(hy);
		const float sz = sinf(hz), cz = cosf(hz);
		const float qx[4] = { sx, 0, 0, cx };
		const float qy[4] = { 0, sy, 0, cy };
		const float qz[4] = { 0, 0, sz, cz };
		float qxy[4];
		QMul(qy, qx, qxy);
		QMul(qz, qxy, qOut);
	}

	void SpringDecay3(float * x, float * v, float halfLife, float dt)
	{
		if(halfLife < 0.005f || dt <= 0.0f) { x[0]=x[1]=x[2]=0.0f; v[0]=v[1]=v[2]=0.0f; return; }
		const float y = (4.0f * 0.69314718f) / halfLife * 0.5f;
		const float e = expf(-y * dt);
		for(int i = 0; i < 3; ++i)
		{
			const float j0 = x[i];
			const float j1 = v[i] + j0 * y;
			x[i] = e * (j0 + j1 * dt);
			v[i] = e * (v[i] - j1 * y * dt);
		}
	}

	void RotateVecByQuat(const float * q, const float * v, float * out)
	{
		// out = v + 2*q_xyz x (q_xyz x v + q_w * v)
		const float cx = q[1]*v[2] - q[2]*v[1] + q[3]*v[0];
		const float cy = q[2]*v[0] - q[0]*v[2] + q[3]*v[1];
		const float cz = q[0]*v[1] - q[1]*v[0] + q[3]*v[2];
		out[0] = v[0] + 2.0f * (q[1]*cz - q[2]*cy);
		out[1] = v[1] + 2.0f * (q[2]*cx - q[0]*cz);
		out[2] = v[2] + 2.0f * (q[0]*cy - q[1]*cx);
	}

	float ComputeLegFootZ(const float * pose, int thigh, int calf, int foot)
	{
		// Compact FK chain: COM(4) -> Pelvis(5) -> Thigh -> Calf -> Foot (local space)
		const int chain[5] = { 4, 5, thigh, calf, foot };
		float pos[3] = { 0.0f, 0.0f, 0.0f };
		float rot[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		for(int i = 0; i < 5; ++i)
		{
			const float * b = pose + chain[i] * 10;
			float step[3];
			RotateVecByQuat(rot, b, step);
			pos[0] += step[0]; pos[1] += step[1]; pos[2] += step[2];
			float nr[4];
			QMul(rot, b + 3, nr);
			const float n = sqrtf(nr[0]*nr[0] + nr[1]*nr[1] + nr[2]*nr[2] + nr[3]*nr[3]);
			if(n > 1e-6f) { rot[0]=nr[0]/n; rot[1]=nr[1]/n; rot[2]=nr[2]/n; rot[3]=nr[3]/n; }
		}
		return pos[2];
	}

	float QuatYawDeg(const float * q)
	{
		const float siny = 2.0f * (q[3] * q[2] + q[0] * q[1]);
		const float cosy = 1.0f - 2.0f * (q[1] * q[1] + q[2] * q[2]);
		return atan2f(siny, cosy) * 57.2957795f;
	}

	void ComposeBoneP(int bone, Tr * local, const float * out, float w)
	{
		// NPC Root [Root] stays 100% native so Havok capsule & camera stay aligned.
		if(bone == 0) return;

		const float * p = out + bone * 10;
		float qn[4];
		ToQuat(local->r, qn);

		float q[4];
		QSlerp(qn, p + 3, w, q);

		// Note: isolated COM/Pelvis Z-yaw lock removed so GASP clips keep natural
		// COM <-> Spine counter-rotation without twisting the torso.

		if(bone == 4)
		{
			// NPC COM [COM ]: preserve natural stride bob + FK foot-ground contact + weight/impulse dip
			const float * r4 = g_rest + 4 * 10;
			auto clampS = [](float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); };
			const float clipBob = clampS(p[2] - r4[2], -6.5f, 6.5f);
			const float totalComZ = clampS(clipBob + g_fkComCorrZ + g_footComDrop, -9.5f, 7.5f);
			local->t[2] += totalComZ * w;

			if(fabsf(g_leanPitch) + fabsf(g_leanRoll) + fabsf(g_bodyYawOffset) > 1e-4f)
			{
				float qPhys[4];
				EulerYXZToQuat(-g_leanPitch * w, g_leanRoll * w, -g_bodyYawOffset * w, qPhys);
				float qCombined[4];
				QMul(qPhys, q, qCombined);
				const float n = sqrtf(qCombined[0]*qCombined[0] + qCombined[1]*qCombined[1] + qCombined[2]*qCombined[2] + qCombined[3]*qCombined[3]);
				if(n > 1e-6f) { q[0]=qCombined[0]/n; q[1]=qCombined[1]/n; q[2]=qCombined[2]/n; q[3]=qCombined[3]/n; }
			}
		}
		else if((bone == 7 || bone == 10) && g_footCompression > 0.01f)
		{
			// Subtle knee bend loading during push-off, braking and steep slopes (L/R Calf)
			float qKnee[4];
			EulerYXZToQuat(g_footCompression * 0.14f * w, 0.0f, 0.0f, qKnee);
			float qCombined[4];
			QMul(q, qKnee, qCombined);
			const float n = sqrtf(qCombined[0]*qCombined[0] + qCombined[1]*qCombined[1] + qCombined[2]*qCombined[2] + qCombined[3]*qCombined[3]);
			if(n > 1e-6f) { q[0]=qCombined[0]/n; q[1]=qCombined[1]/n; q[2]=qCombined[2]/n; q[3]=qCombined[3]/n; }
		}
		else if((bone == 8 || bone == 11) && fabsf(g_anklePitchBias) > 1e-4f)
		{
			// Ground/impulse ankle pitch bias so heels/toes meet the ground (L/R Foot)
			float qAnkle[4];
			EulerYXZToQuat(-g_anklePitchBias * w, 0.0f, 0.0f, qAnkle);
			float qCombined[4];
			QMul(q, qAnkle, qCombined);
			const float n = sqrtf(qCombined[0]*qCombined[0] + qCombined[1]*qCombined[1] + qCombined[2]*qCombined[2] + qCombined[3]*qCombined[3]);
			if(n > 1e-6f) { q[0]=qCombined[0]/n; q[1]=qCombined[1]/n; q[2]=qCombined[2]/n; q[3]=qCombined[3]/n; }
		}
		else if(bone == 24 && (fabsf(g_leanPitch) + fabsf(g_leanRoll) > 1e-4f))
		{
			// Subtle upper-body spine counter-lean on slopes & sharp turns (NPC Spine [Spn0] = bone 24)
			float qSpine[4];
			EulerYXZToQuat(-g_leanPitch * 0.25f * w, g_leanRoll * 0.25f * w, 0.0f, qSpine);
			float qCombined[4];
			QMul(qSpine, q, qCombined);
			const float n = sqrtf(qCombined[0]*qCombined[0] + qCombined[1]*qCombined[1] + qCombined[2]*qCombined[2] + qCombined[3]*qCombined[3]);
			if(n > 1e-6f) { q[0]=qCombined[0]/n; q[1]=qCombined[1]/n; q[2]=qCombined[2]/n; q[3]=qCombined[3]/n; }
		}

		FromQuat(q, local->r);
	}

	void ComposeBone(int bone, Tr * local) { ComposeBoneP(bone, local, g_out, g_frameWeight); }

	// Uma vez por quadro (na passagem "para baixo"): decide a pose final com Inertialization (mola critica).
	void BeginFrame()
	{
		if(!g_qpcReady) { QueryPerformanceFrequency(&g_qpcFreq); QueryPerformanceCounter(&g_qpcLast); g_qpcReady = true; }
		LARGE_INTEGER now; QueryPerformanceCounter(&now);
		float dt = (float)((double)(now.QuadPart - g_qpcLast.QuadPart) / (double)g_qpcFreq.QuadPart);
		g_qpcLast = now;
		if(!(dt >= 0.0f)) dt = 0.0f;
		if(dt > 0.1f) dt = 0.1f;

		if(g_reqActive && g_restReady && FinitePose(g_reqPose))
		{
			const bool jump = (g_curKey != g_reqKey) || g_reqDiscontinuity;
			g_reqDiscontinuity = false;

			if(jump)
			{
				if(g_haveOut && g_weightRaw > 0.05f && g_inertialHalfLife > 0.005f)
				{
					for(int b = 0; b < g_boneCount; ++b)
					{
						const float * qOld = g_out + b * 10 + 3;
						const float * qNew = g_reqPose + b * 10 + 3;
						const float qNewConj[4] = { -qNew[0], -qNew[1], -qNew[2], qNew[3] };
						float qDelta[4];
						QMul(qOld, qNewConj, qDelta);
						float aa[3];
						QuatToAxisAngle(qDelta, aa);
						g_inRotOff[b][0] = aa[0];
						g_inRotOff[b][1] = aa[1];
						g_inRotOff[b][2] = aa[2];
						g_inRotVel[b][0] = g_inRotVel[b][1] = g_inRotVel[b][2] = 0.0f;
					}
					for(int k = 0; k < 3; ++k)
					{
						g_inComPosOff[k] = g_out[4 * 10 + k] - g_reqPose[4 * 10 + k];
						g_inComPosVel[k] = 0.0f;
					}
				}
				else
				{
					memset(g_inRotOff, 0, sizeof(g_inRotOff));
					memset(g_inRotVel, 0, sizeof(g_inRotVel));
					memset(g_inComPosOff, 0, sizeof(g_inComPosOff));
					memset(g_inComPosVel, 0, sizeof(g_inComPosVel));
				}
				g_curKey = g_reqKey;
			}

			const float hl = (g_reqBlend > 0.005f && g_reqBlend < g_inertialHalfLife) ? g_reqBlend : g_inertialHalfLife;
			SpringDecay3(g_inComPosOff, g_inComPosVel, hl, dt);
			memcpy(g_out, g_reqPose, sizeof(g_out));
			for(int k = 0; k < 3; ++k) g_out[4 * 10 + k] += g_inComPosOff[k];

			for(int b = 0; b < g_boneCount; ++b)
			{
				if(fabsf(g_inRotOff[b][0]) + fabsf(g_inRotOff[b][1]) + fabsf(g_inRotOff[b][2]) > 1e-5f ||
				   fabsf(g_inRotVel[b][0]) + fabsf(g_inRotVel[b][1]) + fabsf(g_inRotVel[b][2]) > 1e-5f)
				{
					SpringDecay3(g_inRotOff[b], g_inRotVel[b], hl, dt);
					float qOff[4], qRes[4];
					AxisAngleToQuat(g_inRotOff[b], qOff);
					QMul(qOff, g_reqPose + b * 10 + 3, qRes);
					const float n = sqrtf(qRes[0]*qRes[0] + qRes[1]*qRes[1] + qRes[2]*qRes[2] + qRes[3]*qRes[3]);
					if(n > 1e-6f) { g_out[b*10+3]=qRes[0]/n; g_out[b*10+4]=qRes[1]/n; g_out[b*10+5]=qRes[2]/n; g_out[b*10+6]=qRes[3]/n; }
				}
			}

			// Compute exact FK foot-ground contact correction & COM-Spine yaw diagnostic
			if(g_boneCount > 24 && g_restReady)
			{
				const float restL = ComputeLegFootZ(g_rest, 6, 7, 8);
				const float restR = ComputeLegFootZ(g_rest, 9, 10, 11);
				const float restMin = restL < restR ? restL : restR;

				const float curL = ComputeLegFootZ(g_out, 6, 7, 8);
				const float curR = ComputeLegFootZ(g_out, 9, 10, 11);
				const float curMin = curL < curR ? curL : curR;

				float rawErrZ = restMin - curMin;
				if(rawErrZ < -6.5f) rawErrZ = -6.5f;
				if(rawErrZ > 6.5f) rawErrZ = 6.5f;
				const float alphaFK = 1.0f - expf(-0.69314718f * dt / 0.035f);
				g_fkComCorrZ += (rawErrZ - g_fkComCorrZ) * alphaFK;

				const float yawCom = QuatYawDeg(g_out + 4 * 10 + 3);
				const float yawSpine = QuatYawDeg(g_out + 24 * 10 + 3);
				float dy = yawCom - yawSpine;
				while(dy > 180.0f) dy -= 360.0f;
				while(dy < -180.0f) dy += 360.0f;
				g_diagComSpineYawDeg = dy;
			}

			g_haveOut = true;
			g_weightRaw = g_entryBlend > 0.001f ? g_weightRaw + dt / g_entryBlend : 1.0f;
			if(g_weightRaw > 1.0f) g_weightRaw = 1.0f;
		}
		else
		{
			// sem pedido: a ultima pose desvanece-se para a do motor
			g_curKey = -1;
			if(g_haveOut)
			{
				g_weightRaw = g_exitBlend > 0.001f ? g_weightRaw - dt / g_exitBlend : 0.0f;
				if(g_weightRaw <= 0.0f) { g_weightRaw = 0.0f; g_haveOut = false; g_fkComCorrZ = 0.0f; }
			}
			else { g_weightRaw = 0.0f; g_fkComCorrZ = 0.0f; }
		}

		g_frameWeight = Ease(g_weightRaw);
		InterlockedExchange(&g_frameActive, (g_haveOut && g_frameWeight > 0.0f) ? 1 : 0);

		// os seguidores recebem uma copia da pose deste quadro (a pose e a do jogador)
		if(g_frameActive) { memcpy(g_folOut, g_out, sizeof(g_out)); g_folWeight = g_frameWeight; InterlockedExchange(&g_folFrame, 1); }
		else InterlockedExchange(&g_folFrame, 0);
	}

	// ---- modo novo: escrever os locais antes da passagem ----
	bool BindingStillValid(unsigned entries, unsigned count)
	{
		if(!ReadableMem(entries, count * 0x78)) return false;
		for(int b = 0; b < g_boneCount; ++b)
		{
			const int idx = g_boneEntry[b];
			if(idx < 0) continue;
			if((unsigned)idx >= count) return false;
			if(*(const unsigned *)(entries + (unsigned)idx * 0x78 + 0x70) != g_boneNode[b]) return false;
		}
		return true;
	}

	unsigned MapBonesByName(unsigned entries, unsigned n, int * map);

	bool EntryHasBoneName(unsigned entries, unsigned count, int bone, int entry)
	{
		if(entry < 0 || (unsigned)entry >= count) return false;
		const unsigned chars = *(const unsigned *)(entries + (unsigned)entry * 0x78 + 0x74);
		if(!chars || !ReadableMem(chars, 128)) return false;
		const char * expected = g_boneNames[bone];
		const size_t length = strlen(expected);
		return length > 0 && length < 128 && _strnicmp((const char *)chars, expected, length) == 0 && ((const char *)chars)[length] == 0;
	}

	// XP32/XPMSE and other extended rigs can rebuild the flattened entry nodes
	// after the initial actor binding. The entry's old node pointer is then stale
	// even though the canonical bone is still present. Rebind by name while the
	// player update is paused, and only reject the pose if the names really moved
	// or one of the required body bones disappeared.
	bool RefreshBindingForPass(unsigned flat, unsigned entries, unsigned count)
	{
		if(!ReadableMem(entries, count * 0x78)) return false;
		bool namesMatch = true;
		for(int bone = 0; bone < g_boneCount; ++bone)
			if(g_boneEntry[bone] >= 0 && !EntryHasBoneName(entries, count, bone, g_boneEntry[bone])) { namesMatch = false; break; }

		unsigned rebound = 0;
		if(!namesMatch)
		{
			int map[kSceneMaxBones];
			rebound = MapBonesByName(entries, count, map);
			static const int required[] = { 4, 5, 6, 7, 8, 9, 10, 11, 24, 25, 26 };
			for(size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i)
				if(map[required[i]] < 0) return false;
			for(int bone = 0; bone < g_boneCount; ++bone) { g_boneEntry[bone] = map[bone]; g_writtenValid[bone] = false; }
		}

		unsigned nodesChanged = 0;
		for(int bone = 0; bone < g_boneCount; ++bone)
		{
			const int idx = g_boneEntry[bone];
			if(idx < 0) { if(g_boneNode[bone]) { g_boneNode[bone] = 0; g_writtenValid[bone] = false; ++nodesChanged; } continue; }
			if((unsigned)idx >= count || !EntryHasBoneName(entries, count, bone, idx)) return false;
			const unsigned node = *(const unsigned *)(entries + (unsigned)idx * 0x78 + 0x70);
			if(node && !ReadableMem(node, 0x58)) return false;
			if(node != g_boneNode[bone])
			{
				g_boneNode[bone] = node;
				g_writtenValid[bone] = false;
				++nodesChanged;
			}
		}
		if(rebound || nodesChanged)
			_MESSAGE("pose engine: live flattened skeleton refreshed by bone name; %u entries remapped, %u scene-node pointers updated (flat %08X)", rebound, nodesChanged, flat);
		InterlockedExchange(&g_fault, 0);
		return true;
	}

	unsigned ApplyLocals(unsigned entries)
	{
		unsigned wrote = 0;
		static const int probeBones[] = { 4, 5, 6, 7, 8, 9, 10, 11, 24, 25, 26, 35, 36 };
	const bool logProbe = InterlockedCompareExchange(&g_retargetProbeLogged, 1, 0) == 0;
		for(int b = 0; b < g_boneCount; ++b)
		{
			const int idx = g_boneEntry[b];
			if(idx < 0) continue;

			const unsigned e = entries + (unsigned)idx * 0x78;
			const unsigned node = g_boneNode[b];
			float * rot = node ? (float *)(node + 0x20) : (float *)(e + 0x00);
			float * tr  = node ? (float *)(node + 0x44) : (float *)(e + 0x24);

			Tr cur;
			memcpy(cur.r, rot, 36); memcpy(cur.t, tr, 12); cur.s = 1.0f;

			// se o que la esta e o que escrevemos ha pouco (outra passagem do mesmo quadro), o "nativo" e o que guardamos
			const bool ours = g_writtenValid[b] && memcmp(cur.r, g_written[b].r, 36) == 0 && (b != 4 || memcmp(cur.t, g_written[b].t, 12) == 0);
			if(!ours) g_native[b] = cur;

			if(logProbe)
			{
				for(size_t i = 0; i < sizeof(probeBones) / sizeof(probeBones[0]); ++i)
				{
					const int probe = probeBones[i];
					if(probe != b) continue;
					float nativeQ[4];
					ToQuat(g_native[b].r, nativeQ);
					const float * authored = g_out + b * 10;
					const float * reference = g_rest + b * 10;
					_MESSAGE("MISL retarget probe: bone=%s nativeQ=(%.5f,%.5f,%.5f,%.5f) restQ=(%.5f,%.5f,%.5f,%.5f) sampledQ=(%.5f,%.5f,%.5f,%.5f) nativeT=(%.3f,%.3f,%.3f) restT=(%.3f,%.3f,%.3f) sampledT=(%.3f,%.3f,%.3f) weight=%.2f",
						g_boneNames[b],
						(double)nativeQ[0], (double)nativeQ[1], (double)nativeQ[2], (double)nativeQ[3],
						(double)reference[3], (double)reference[4], (double)reference[5], (double)reference[6],
						(double)authored[3], (double)authored[4], (double)authored[5], (double)authored[6],
						(double)g_native[b].t[0], (double)g_native[b].t[1], (double)g_native[b].t[2],
						(double)reference[0], (double)reference[1], (double)reference[2],
						(double)authored[0], (double)authored[1], (double)authored[2], (double)g_frameWeight);
				}
			}

			Tr local = g_native[b];
			ComposeBone(b, &local);

			memcpy(rot, local.r, 36);
			if(b == 4) memcpy(tr, local.t, 12);
			g_written[b] = local;
			if(b != 4) memcpy(g_written[b].t, cur.t, 12);
			g_writtenValid[b] = true;
			++wrote;
		}
		return wrote;
	}

	unsigned CountOverwritten(unsigned entries)
	{
		unsigned bad = 0;
		for(int b = 0; b < g_boneCount; ++b)
		{
			const int idx = g_boneEntry[b];
			if(idx < 0 || !g_writtenValid[b]) continue;
			const unsigned e = entries + (unsigned)idx * 0x78;
			const unsigned node = g_boneNode[b];
			const float * rot = node ? (const float *)(node + 0x20) : (const float *)(e + 0x00);
			if(memcmp(rot, g_written[b].r, 36) != 0) ++bad;
		}
		return bad;
	}

	// ---- seguidores: a pose do jogador aplicada ao esqueleto de outros atores (ate 3) ----
	struct FolTarget
	{
		unsigned		actor, root, flat;
		int				boneEntry[kSceneMaxBones];
		unsigned		boneNode[kSceneMaxBones];
		Tr				written[kSceneMaxBones], native[kSceneMaxBones];
		bool			writtenValid[kSceneMaxBones];
		volatile LONG	on, busy;
		bool			bound;
	};
	FolTarget		g_fol[3];

	int FollowerIndex(unsigned self)
	{
		for(int i = 0; i < 3; ++i) if(g_fol[i].bound && g_fol[i].flat == self) return i;
		return -1;
	}

	// Antes de uma passagem da tabela achatada de um seguidor: escreve-lhe os locais, como ao jogador.
	bool FollowerPrePass(int i, unsigned flat, unsigned * entriesOut)
	{
		FolTarget & f = g_fol[i];
		if(!f.on || !g_folFrame || g_folWeight <= 0.0f) return false;

		unsigned entries, count;
		if(!FlatArray(flat, &entries, &count) || !ReadableMem(entries, count * 0x78)) return false;
		for(int b = 0; b < g_boneCount; ++b)
		{
			const int idx = f.boneEntry[b];
			if(idx < 0) continue;
			if((unsigned)idx >= count || *(const unsigned *)(entries + (unsigned)idx * 0x78 + 0x70) != f.boneNode[b]) { f.bound = false; return false; }
		}
		if(InterlockedCompareExchange(&f.busy, 1, 0) != 0) return false;

		float out[kSceneMaxBones * 10];
		memcpy(out, g_folOut, sizeof(out));
		const float w = g_folWeight;
		for(int b = 0; b < g_boneCount; ++b)
		{
			const int idx = f.boneEntry[b];
			if(idx < 0) continue;

			const unsigned e = entries + (unsigned)idx * 0x78;
			const unsigned node = f.boneNode[b];
			float * rot = node ? (float *)(node + 0x20) : (float *)(e + 0x00);
			float * tr  = node ? (float *)(node + 0x44) : (float *)(e + 0x24);

			Tr cur;
			memcpy(cur.r, rot, 36); memcpy(cur.t, tr, 12); cur.s = 1.0f;
			const bool ours = f.writtenValid[b] && memcmp(cur.r, f.written[b].r, 36) == 0 && (b != 4 || memcmp(cur.t, f.written[b].t, 12) == 0);
			if(!ours) f.native[b] = cur;

			Tr local = f.native[b];
			ComposeBoneP(b, &local, out, w);

			memcpy(rot, local.r, 36);
			if(b == 4) memcpy(tr, local.t, 12);
			f.written[b] = local;
			if(b != 4) memcpy(f.written[b].t, cur.t, 12);
			f.writtenValid[b] = true;
		}
		InterlockedExchange(&f.busy, 0);
		*entriesOut = entries;
		return true;
	}

	void LogStats(unsigned flat)
	{
		const DWORD now = GetTickCount();
		if(now - g_lastStatLog < 1000) return;
		g_lastStatLog = now;
		unsigned bound = 0;
		for(int b = 0; b < g_boneCount; ++b) if(g_boneEntry[b] >= 0) ++bound;
		_MESSAGE("pose: mode %d, weight %.2f, %u bones bound | passes posed (down/sel/rigid/transform/world): %ld/%ld/%ld/%ld/%ld | overwritten by the engine after the pass: %ld/%ld/%ld/%ld/%ld",
				 g_poseMode, (double)g_frameWeight, bound,
				 g_passApplied[kDownward], g_passApplied[kSelected], g_passApplied[kRigid], g_passApplied[kTransform], g_passApplied[kWorld],
				 g_passOverwritten[kDownward], g_passOverwritten[kSelected], g_passOverwritten[kRigid], g_passOverwritten[kTransform], g_passOverwritten[kWorld]);
		for(int k = 0; k < kKinds; ++k) { g_passApplied[k] = 0; g_passOverwritten[k] = 0; }
	}

	// Antes de cada passagem da tabela achatada do jogador.
	bool PrePass(int kind, unsigned flat, unsigned * entriesOut)
	{
		if(kind == kDownward)
		{
			if(g_tickCb) g_tickCb();			// a logica de jogo decide a pose deste quadro
			BeginFrame();
		}
		if(!g_frameActive) { if(kind == kDownward) LogPassDiagnostic("no-active-frame", kind, flat, 0, 0); return false; }

		unsigned entries, count;
		if(!FlatArray(flat, &entries, &count)) { LogPassDiagnostic("flat-array-invalid", kind, flat, 0, 0); return false; }
		if(InterlockedCompareExchange(&g_inPose, 1, 0) != 0) { LogPassDiagnostic("pose-writer-busy", kind, flat, entries, count); return false; }
		if(!BindingStillValid(entries, count) && !RefreshBindingForPass((unsigned)flat, entries, count))
		{
			InterlockedExchange(&g_fault, 1);
			InterlockedExchange(&g_inPose, 0);
			LogPassDiagnostic("bone-rebind-failed", kind, flat, entries, count);
			return false;
		}

		const unsigned wrote = ApplyLocals(entries);
		InterlockedExchange(&g_inPose, 0);
		InterlockedIncrement(&g_passApplied[kind]);
		if(kind == kDownward) InterlockedIncrement(&g_framesPosed);
		*entriesOut = entries;
		if(kind == kDownward && wrote == 0) LogPassDiagnostic("applied-zero-bones", kind, flat, entries, count);
		return true;
	}

	void PostPassAudit(int kind, unsigned flat, unsigned entries)
	{
		const unsigned bad = CountOverwritten(entries);
		if(bad) InterlockedExchangeAdd(&g_passOverwritten[kind], 1);
		if(kind == kDownward) LogStats(flat);
	}

	// ---- modo antigo (PoseMode=0): recalcula o mundo de toda a hierarquia DEPOIS da passagem e escreve-o ----
	Tr g_live[1024], g_world[1024];

	void ReadWorld(unsigned base, unsigned rotOff, unsigned tOff, unsigned sOff, Tr * out)
	{
		memcpy(out->r, (const void *)(base + rotOff), 36);
		memcpy(out->t, (const void *)(base + tOff), 12);
		out->s = *(const float *)(base + sOff);
	}

	void WriteWorld(unsigned base, unsigned rotOff, unsigned tOff, unsigned sOff, const Tr & w)
	{
		memcpy((void *)(base + rotOff), w.r, 36);
		memcpy((void *)(base + tOff), w.t, 12);
		*(float *)(base + sOff) = w.s;
	}

	bool ComputeWorlds(unsigned flat, unsigned entries, unsigned count)
	{
		int boneOfEntry[1024];
		for(unsigned i = 0; i < count; ++i) boneOfEntry[i] = -1;
		for(int b = 0; b < g_boneCount; ++b)
			if(g_boneEntry[b] >= 0 && (unsigned)g_boneEntry[b] < count) boneOfEntry[g_boneEntry[b]] = b;

		Tr root;
		ReadWorld(flat, 0x54, 0x78, 0x84, &root);

		for(unsigned i = 0; i < count; ++i)
		{
			const unsigned e = entries + i * 0x78;
			if(!ReadableMem(e, 0x78)) return false;
			ReadWorld(e, 0x34, 0x58, 0x64, &g_live[i]);
		}

		for(unsigned i = 0; i < count; ++i)
		{
			const unsigned e = entries + i * 0x78;
			const int parent = (int)(short)(*(const unsigned short *)(e + 0x68));
			if(parent >= (int)i) return false;

			Tr inv, local;
			Inv(parent >= 0 ? g_live[parent] : root, &inv);
			Mul(inv, g_live[i], &local);					// local efetiva

			const int bone = boneOfEntry[i];
			if(bone >= 0) ComposeBone(bone, &local);
			Mul(parent >= 0 ? g_world[parent] : root, local, &g_world[i]);
		}
		return true;
	}

	void LegacyPostPass(unsigned flat)
	{
		if(!g_frameActive) { LogPassDiagnostic("legacy-no-active-frame", kDownward, flat, 0, 0); return; }
		unsigned entries, count;
		if(!FlatArray(flat, &entries, &count)) { LogPassDiagnostic("legacy-flat-array-invalid", kDownward, flat, 0, 0); return; }
		if(InterlockedCompareExchange(&g_inPose, 1, 0) != 0) { LogPassDiagnostic("legacy-pose-writer-busy", kDownward, flat, entries, count); return; }
		if(ComputeWorlds(flat, entries, count))
		{
			for(unsigned i = 0; i < count; ++i)
			{
				const unsigned e = entries + i * 0x78;
				WriteWorld(e, 0x34, 0x58, 0x64, g_world[i]);
				const unsigned node = *(const unsigned *)(e + 0x70);
				if(node && ReadableMem(node + 0x54, 0x34)) WriteWorld(node, 0x54, 0x78, 0x84, g_world[i]);
			}
			InterlockedIncrement(&g_framesPosed);
			InterlockedIncrement(&g_passApplied[kDownward]);
			LogPassDiagnostic("legacy-applied", kDownward, flat, entries, count);
			LogStats(flat);
		}
		else LogPassDiagnostic("legacy-hierarchy-rejected", kDownward, flat, entries, count);
		InterlockedExchange(&g_inPose, 0);
	}

	typedef void (__thiscall * Fn2)(void *, void *, unsigned);	// (this, dados, flags)  ret 8
	typedef void (__thiscall * Fn1)(void *, void *);			// (this, dados)         ret 4

	template<int T, int K> struct Pass2
	{
		static Fn2 original;
		static void __fastcall call(void * self, void *, void * data, unsigned flags)
		{
			Count(K, self);
			if(T == kFlatTree && g_poseMode == 1)
			{
				const int fi = FollowerIndex((unsigned)self);
				if(fi >= 0)
				{
					unsigned entries = 0;
					FollowerPrePass(fi, (unsigned)self, &entries);
					original(self, data, flags);
					return;
				}
			}
			const bool player = (T == kFlatTree) && ((unsigned)self == g_playerFlat) && g_playerFlat;
			if(player && g_poseMode == 1)
			{
				unsigned entries = 0;
				const bool posed = PrePass(K, (unsigned)self, &entries);
				original(self, data, flags);
				if(posed) PostPassAudit(K, (unsigned)self, entries);
				return;
			}

			original(self, data, flags);
			if(player && K == kDownward)
			{
				if(g_tickCb) g_tickCb();
				BeginFrame();
				LegacyPostPass((unsigned)self);
			}
		}
	};
	template<int T, int K> Fn2 Pass2<T, K>::original = NULL;

	template<int T, int K> struct Pass1
	{
		static Fn1 original;
		static void __fastcall call(void * self, void *, void * data)
		{
			Count(K, self);
			if(T == kFlatTree && K == kTransform && g_poseMode == 1)
			{
				const int fi = FollowerIndex((unsigned)self);
				if(fi >= 0)
				{
					unsigned entries = 0;
					FollowerPrePass(fi, (unsigned)self, &entries);
					original(self, data);
					return;
				}
			}
			const bool player = (T == kFlatTree) && (K == kTransform) && ((unsigned)self == g_playerFlat) && g_playerFlat;
			if(player && g_poseMode == 1)
			{
				unsigned entries = 0;
				const bool posed = PrePass(K, (unsigned)self, &entries);
				original(self, data);
				if(posed) PostPassAudit(K, (unsigned)self, entries);
				return;
			}
			original(self, data);
		}
	};
	template<int T, int K> Fn1 Pass1<T, K>::original = NULL;

	// Escreve o ponteiro novo na vtable, de forma atomica, e devolve o antigo.
	template<class Fn> bool Patch(int table, int kind, void * hook, Fn * original)
	{
		volatile LONG * entry = (volatile LONG *)(kVtable[table] + 4 * kSlot[kind]);

		const unsigned previous = (unsigned)*entry;
		HMODULE owner = NULL;
		GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						   (LPCSTR)previous, &owner);
		const bool ours = owner == GetModuleHandleA(NULL);

		*original = (Fn)previous;

		DWORD old = 0;
		if(!VirtualProtect((LPVOID)entry, 4, PAGE_READWRITE, &old))
		{
			_MESSAGE("hooks: %s %s: VirtualProtect failed", kTableName[table], kKindName[kind]);
			return false;
		}
		InterlockedExchange(entry, (LONG)hook);
		VirtualProtect((LPVOID)entry, 4, old, &old);
		FlushInstructionCache(GetCurrentProcess(), (LPCVOID)entry, 4);

		if(!ours) _MESSAGE("hooks: %s %s: the slot already belonged to another module (%08X) - chained", kTableName[table], kKindName[kind], previous);
		return true;
	}

	template<int T, int K> bool Install2() { return Patch(T, K, (void *)&Pass2<T, K>::call, &Pass2<T, K>::original); }
	template<int T, int K> bool Install1() { return Patch(T, K, (void *)&Pass1<T, K>::call, &Pass1<T, K>::original); }

	DWORD WINAPI ReportThread(LPVOID)
	{
		LONG lastRoot[kKinds] = { 0 }, lastFlat[kKinds] = { 0 };

		for(int round = 1; round <= 3; ++round)
		{
			Sleep(5000);

			char line[400];
			int n = _snprintf_s(line, sizeof(line), _TRUNCATE, "hooks: after %d s, calls per second (root / flat tree):", round * 5);
			for(int k = 0; k < kKinds && n > 0; ++k)
			{
				const LONG r = g_rootCalls[k], f = g_flatCalls[k];
				n += _snprintf_s(line + n, sizeof(line) - n, _TRUNCATE, "  %s %ld/%ld", kKindName[k], (r - lastRoot[k]) / 5, (f - lastFlat[k]) / 5);
				lastRoot[k] = r; lastFlat[k] = f;
			}
			_MESSAGE("%s", line);

			const LONG nThreads = g_threadCount < 8 ? g_threadCount : 8;
			char threads[160] = "";
			int m = 0;
			for(LONG i = 0; i < nThreads && m >= 0; ++i)
				m += _snprintf_s(threads + m, sizeof(threads) - m, _TRUNCATE, " %lu", (unsigned long)g_threads[i]);
			_MESSAGE("hooks:   threads that updated the player's skeleton:%s   (plugin was loaded on thread %lu)",
					 threads, (unsigned long)g_loadThread);
		}
		return 0;
	}
}

void InstallSceneHooks()
{
	g_loadThread = GetCurrentThreadId();

	// Os mesmos 16 pontos que o FreeClimb usa no SE: 3 tabelas x 3 passagens, 3 de transformacao, 4 de mundo.
	unsigned installed = 0;
	installed += Install2<kNiNode,     kDownward>();	installed += Install2<kNiNode,     kSelected>();	installed += Install2<kNiNode,     kRigid>();
	installed += Install2<kBSFadeNode, kDownward>();	installed += Install2<kBSFadeNode, kSelected>();	installed += Install2<kBSFadeNode, kRigid>();
	installed += Install2<kFlatTree,   kDownward>();	installed += Install2<kFlatTree,   kSelected>();	installed += Install2<kFlatTree,   kRigid>();

	installed += Install1<kNiNode,     kTransform>();
	installed += Install1<kBSFadeNode, kTransform>();
	installed += Install1<kFlatTree,   kTransform>();

	installed += Install1<kNiNode,     kWorld>();
	installed += Install1<kBSFadeNode, kWorld>();
	installed += Install1<kFlatTree,   kWorld>();
	installed += Install1<kNiAVObject, kWorld>();

	_MESSAGE("hooks: %u of 16 pass-through hooks installed (they only count calls)", installed);
}

void SceneHooksSetTarget(unsigned root, unsigned flat)
{
	g_playerRoot = root;
	g_playerFlat = flat;
	_MESSAGE("hooks: counting the player's skeleton: root=%08X flat=%08X", root, flat);
}

void SceneHooksStartReport()
{
	HANDLE t = CreateThread(NULL, 0, ReportThread, NULL, 0, NULL);
	if(t) CloseHandle(t);
}

namespace
{
	// Atribui a cada osso canonico o no (ou so a entrada) de que e feito. Chamar com o bloqueio g_inPose.
	void FillBoneNodes(unsigned flat)
	{
		unsigned entries, count;
		for(int b = 0; b < g_boneCount; ++b) { g_boneNode[b] = 0; g_writtenValid[b] = false; }
		if(!flat || !FlatArray(flat, &entries, &count) || !ReadableMem(entries, count * 0x78)) return;

		for(int b = 0; b < g_boneCount; ++b)
		{
			const int idx = g_boneEntry[b];
			if(idx < 0 || (unsigned)idx >= count) { g_boneEntry[b] = -1; continue; }
			const unsigned node = *(const unsigned *)(entries + (unsigned)idx * 0x78 + 0x70);
			if(node && !ReadableMem(node, 0x58)) { g_boneEntry[b] = -1; continue; }	// no ilegivel: nao mexer
			g_boneNode[b] = node;
		}
	}

	// Liga os ossos do catalogo MISL as entradas da tabela achatada, pelo nome (sem distinguir maiusculas). Ficam de
	// fora os ossos que o motor controla (raiz, folhas auxiliares, equipamento, camaras). Devolve quantos ficaram ligados.
	//
	// UMA passagem pelas entradas. Cada entrada e validada uma unica vez.
	// comparacao: num esqueleto de 640 entradas (CME, SOS, Devourment...) sao dezenas de milhares de chamadas, segundos na
	// thread principal ao carregar no salto - o jogo parecia bloqueado. Agora cada entrada e validada uma unica vez.
	unsigned MapBonesByName(unsigned entries, unsigned n, int * map)
	{
		static const int engineOwned[] = { 0, 1, 2, 3, 33, 34, 42, 43, 60, 61, 62, 63, 64, 65, 66, 97, 98 };
		const char * names[kSceneMaxBones];
		unsigned lens[kSceneMaxBones];
		bool want[kSceneMaxBones];
		for(int b = 0; b < g_boneCount; ++b)
		{
			map[b] = -1;
			want[b] = true;
			for(size_t k = 0; k < sizeof(engineOwned) / sizeof(engineOwned[0]); ++k) if(engineOwned[k] == b) want[b] = false;
			names[b] = g_boneNames[b];
			lens[b] = names[b] ? (unsigned)strlen(names[b]) : 0;
			if(!names[b] || lens[b] == 0 || lens[b] > 127) want[b] = false;
		}

		if(!ReadableMem(entries, n * 0x78)) return 0;					// a tabela inteira, de uma vez

		unsigned bound = 0;
		for(unsigned i = 0; i < n; ++i)
		{
			const unsigned chars = *(const unsigned *)(entries + i * 0x78 + 0x74);
			if(!chars || !ReadableMem(chars, 128)) continue;
			const char * s = (const char *)chars;
			for(int b = 0; b < g_boneCount; ++b)
			{
				if(!want[b]) continue;
				if(_strnicmp(s, names[b], lens[b]) == 0 && s[lens[b]] == 0) { map[b] = (int)i; want[b] = false; ++bound; }
			}
		}
		return bound;
	}
}

void SceneHooksConfigure(int poseMode, float entryBlend, float exitBlend)
{
	g_poseMode = (poseMode == 0) ? 0 : 1;
	g_entryBlend = entryBlend < 0.0f ? 0.0f : (entryBlend > 1.0f ? 1.0f : entryBlend);
	g_exitBlend = exitBlend < 0.0f ? 0.0f : (exitBlend > 1.5f ? 1.5f : exitBlend);
}

void SceneHooksSetExitBlend(float seconds)
{
	g_exitBlend = seconds < 0.0f ? 0.0f : (seconds > 1.5f ? 1.5f : seconds);
}

void SceneHooksSetInertialHalfLife(float seconds)
{
	g_inertialHalfLife = seconds < 0.01f ? 0.01f : (seconds > 0.50f ? 0.50f : seconds);
}

void SceneHooksSetBodyPhysics(float leanPitchRad, float leanRollRad, float bodyYawOffsetRad)
{
	auto clampP = [](float v, float lo, float hi) { return !(v == v) ? 0.0f : (v < lo ? lo : (v > hi ? hi : v)); };
	g_leanPitch = clampP(leanPitchRad, -0.30f, 0.30f);
	g_leanRoll = clampP(leanRollRad, -0.30f, 0.30f);
	g_bodyYawOffset = clampP(bodyYawOffsetRad, -0.45f, 0.45f);
}

void SceneHooksSetFootPhysics(float comDropUnits, float anklePitchRad, float footCompression, float groundSpeedRatio)
{
	auto clampP = [](float v, float lo, float hi) { return !(v == v) ? 0.0f : (v < lo ? lo : (v > hi ? hi : v)); };
	g_footComDrop = clampP(comDropUnits, -5.5f, 2.0f);
	g_anklePitchBias = clampP(anklePitchRad, -0.28f, 0.28f);
	g_footCompression = clampP(footCompression, 0.0f, 1.0f);
	g_groundSpeedRatio = clampP(groundSpeedRatio, 0.0f, 2.0f);
}

void SceneHooksGetFootDiag(float * fkComCorrZ, float * comToSpineYawDeg)
{
	if(fkComCorrZ) *fkComCorrZ = g_fkComCorrZ;
	if(comToSpineYawDeg) *comToSpineYawDeg = g_diagComSpineYawDeg;
}

void SceneHooksBindBones(const int * entryIndex)
{
	InterlockedExchange(&g_retargetProbeLogged, 0);
	for(int spin = 0; spin < 200 && InterlockedCompareExchange(&g_inPose, 1, 0) != 0; ++spin) Sleep(1);
	unsigned bound = 0;
	for(int b = 0; b < g_boneCount; ++b)
	{
		g_boneEntry[b] = entryIndex[b];
		if(entryIndex[b] >= 0) ++bound;
	}
	FillBoneNodes(g_playerFlat);
	InterlockedExchange(&g_inPose, 0);

	memset(g_rest, 0, sizeof(g_rest));
	memcpy(g_rest, fc::canonicalBoneRest.data(), sizeof(fc::canonicalBoneRest));
	g_restReady = 1;
	unsigned withNode = 0;
	for(int b = 0; b < g_boneCount; ++b) if(g_boneEntry[b] >= 0 && g_boneNode[b]) ++withNode;
	_MESSAGE("pose engine: %u of %d catalog bones are bound to flat-table entries (%u of them have a scene node); rest pose %s",
			 bound, (int)g_boneCount, withNode, g_restReady ? "loaded" : "NOT available");
}

bool SceneHooksConfigureBoneCatalog(int boneCount, const char * const * names, const float * restPose)
{
	if(boneCount < 1 || boneCount > kSceneMaxBones || !names || !restPose) return false;
	for(int b = 0; b < boneCount; ++b) if(!names[b] || !names[b][0] || strlen(names[b]) >= sizeof(g_boneNames[b])) return false;
	bool locked = false;
	for(int spin = 0; spin < 200; ++spin) { if(InterlockedCompareExchange(&g_inPose, 1, 0) == 0) { locked = true; break; } Sleep(1); }
	if(!locked) return false;
	memset(g_boneNames, 0, sizeof(g_boneNames));
	memset(g_boneEntry, 0xFF, sizeof(g_boneEntry));
	memset(g_boneNode, 0, sizeof(g_boneNode));
	memset(g_writtenValid, 0, sizeof(g_writtenValid));
	memset(g_rest, 0, sizeof(g_rest));
	for(int b = 0; b < boneCount; ++b) strcpy_s(g_boneNames[b], names[b]);
	memcpy(g_rest, restPose, (size_t)boneCount * 10 * sizeof(float));
	InterlockedExchange(&g_boneCount, boneCount);
	InterlockedExchange(&g_restReady, 1);
	InterlockedExchange(&g_inPose, 0);
	_MESSAGE("pose engine: MISL catalog configured with %d bones; live scene nodes will be matched by name", boneCount);
	return true;
}

void SceneHooksSetPose(bool active, const float * pose990, int key, float blendSeconds, bool discontinuity)
{
	if(active && pose990)
	{
		memcpy(g_reqPose, pose990, (size_t)g_boneCount * 10 * sizeof(float));
		g_reqKey = key;
		g_reqBlend = blendSeconds;
		if(discontinuity) g_reqDiscontinuity = true;
	}
	InterlockedExchange(&g_reqActive, (active && pose990) ? 1 : 0);
}

int SceneHooksBoundBones()
{
	int n = 0;
	for(int b = 0; b < g_boneCount; ++b) if(g_boneEntry[b] >= 0) ++n;
	return n;
}

bool SceneHooksIsPlaying()
{
	return g_frameActive != 0;
}

bool SceneHooksPoseRequested()
{
	return g_reqActive != 0;
}

int SceneHooksPoseMode()
{
	return g_poseMode;
}

bool SceneHooksPoseFaulted()
{
	return InterlockedExchange(&g_fault, 0) != 0;
}

void SceneHooksStartPoseTest() {}

bool SceneHooksRootForward(float * x, float * y)
{
	const unsigned root = g_playerRoot;
	if(!root || !ReadableMem(root + 0x54, 36)) return false;

	const float * r = (const float *)(root + 0x54);		// rotacao mundial do no raiz, linhas
	const float fx = r[1], fy = r[4];						// coluna 1 = o eixo Y local (frente) no mundo
	const float len = sqrtf(fx * fx + fy * fy);
	if(!(len >= 0.001f) || len > 1.0e6f) return false;		// NaN, infinito ou zero: sem direcao (um NaN no Havok pode bloquear o jogo)

	*x = fx / len; *y = fy / len;
	return true;
}

void SceneHooksSetTick(SceneTickCallback cb)
{
	g_tickCb = cb;
}

// ----------------------------------------------------------------------------------------------
// Reencontrar o esqueleto do jogador. Chamar na thread principal (ao carregar numa tecla).
bool SceneHooksRefreshTarget()
{
	const unsigned kFlatVtable = 0x011186A4;						// BSFlattenedBoneTree

	const unsigned player = ReadableMem(0x01310588, 4) ? *(const unsigned *)0x01310588 : 0;
	if(!player || !ReadableMem(player, 4)) return false;
	const unsigned vtable = *(const unsigned *)player;
	if(!ReadableMem(vtable + 0x6F * 4, 4)) return false;

	typedef unsigned (__thiscall * GetRoot_t)(void *, unsigned);
	const GetRoot_t getRoot = (GetRoot_t)*(const unsigned *)(vtable + 0x6F * 4);
	const unsigned root = getRoot((void *)player, 0);
	if(!root || !ReadableMem(root, 0xC0)) return false;

	// procura a tabela achatada entre os descendentes da raiz (poucos niveis)
	unsigned flat = 0;
	unsigned level[3][64]; unsigned count[3] = { 1, 0, 0 };
	level[0][0] = root;
	for(int depth = 0; depth < 3 && !flat; ++depth)
	{
		for(unsigned i = 0; i < count[depth] && !flat; ++i)
		{
			const unsigned node = level[depth][i];
			if(!ReadableMem(node, 0xC0)) continue;
			if(*(const unsigned *)node == kFlatVtable) { flat = node; break; }
			if(depth == 2) continue;

			const unsigned data = *(const unsigned *)(node + 0xAC);
			const unsigned bound = *(const unsigned short *)(node + 0xB2);
			if(!data || bound == 0 || bound > 64 || !ReadableMem(data, bound * 4)) continue;
			for(unsigned c = 0; c < bound && count[depth + 1] < 64; ++c)
			{
				const unsigned child = *(const unsigned *)(data + 4 * c);
				if(child) level[depth + 1][count[depth + 1]++] = child;
			}
		}
	}
	if(!flat) return false;

	unsigned entries, n;
	if(!FlatArray(flat, &entries, &n)) return false;

	if(root == g_playerRoot && flat == g_playerFlat)
	{
		// nada mudou na raiz; mas confirma que as ligacoes continuam a bater certo com as entradas
		if(BindingStillValid(entries, n)) return true;
		_MESSAGE("pose engine: the flat table entries changed under the same skeleton - binding again");
	}

	// liga os ossos canonicos as entradas, pelo nome (sem distinguir maiusculas)
	const DWORD tBind = GetTickCount();
	int map[kSceneMaxBones];
	MapBonesByName(entries, n, map);

	// trocar tudo de uma vez, sem a thread do esqueleto estar a meio de uma pose
	for(int spin = 0; spin < 200 && InterlockedCompareExchange(&g_inPose, 1, 0) != 0; ++spin) Sleep(1);
	unsigned bound = 0;
	for(int bone = 0; bone < g_boneCount; ++bone) { g_boneEntry[bone] = map[bone]; if(map[bone] >= 0) ++bound; }
	g_playerRoot = root;
	g_playerFlat = flat;
	FillBoneNodes(flat);
	InterlockedExchange(&g_fault, 0);
	InterlockedExchange(&g_inPose, 0);

	_MESSAGE("pose engine: skeleton target refreshed - root %08X, flat table %08X (%u entries), %u of %d MISL bones bound (%lu ms)", root, flat, n, bound, (int)g_boneCount, (unsigned long)(GetTickCount() - tBind));
	static const int coreBones[] = { 4, 5, 24, 25, 26, 6, 7, 8, 9, 10, 11 };
	for(size_t i = 0; i < sizeof(coreBones) / sizeof(coreBones[0]); ++i)
	{
		const int bone = coreBones[i];
		_MESSAGE("pose engine: core bone %d (%s) -> entry %d, scene node %08X", bone,
			g_boneNames[bone], g_boneEntry[bone], g_boneNode[bone]);
	}
	return bound > 0;
}

// ----------------------------------------------------------------------------------------------
// Seguidores: a mesma pose do jogador aplicada ao esqueleto de outros atores (ate 3).
bool SceneHooksBindFollower(int slot, void * actorPtr)
{
	if(slot < 0 || slot > 2 || !actorPtr) return false;
	const unsigned kFlatVtable = 0x011186A4;
	const unsigned actor = (unsigned)actorPtr;
	if(!ReadableMem(actor, 4)) return false;
	const unsigned vtable = *(const unsigned *)actor;
	if(!ReadableMem(vtable + 0x6F * 4, 4)) return false;

	typedef unsigned (__thiscall * GetRoot_t)(void *, unsigned);
	const GetRoot_t getRoot = (GetRoot_t)*(const unsigned *)(vtable + 0x6F * 4);
	const unsigned root = getRoot((void *)actor, 0);
	if(!root || !ReadableMem(root, 0xC0)) return false;

	unsigned flat = 0;
	unsigned level[3][64]; unsigned count[3] = { 1, 0, 0 };
	level[0][0] = root;
	for(int depth = 0; depth < 3 && !flat; ++depth)
	{
		for(unsigned i = 0; i < count[depth] && !flat; ++i)
		{
			const unsigned node = level[depth][i];
			if(!ReadableMem(node, 0xC0)) continue;
			if(*(const unsigned *)node == kFlatVtable) { flat = node; break; }
			if(depth == 2) continue;

			const unsigned data = *(const unsigned *)(node + 0xAC);
			const unsigned bound = *(const unsigned short *)(node + 0xB2);
			if(!data || bound == 0 || bound > 64 || !ReadableMem(data, bound * 4)) continue;
			for(unsigned c = 0; c < bound && count[depth + 1] < 64; ++c)
			{
				const unsigned child = *(const unsigned *)(data + 4 * c);
				if(child) level[depth + 1][count[depth + 1]++] = child;
			}
		}
	}
	if(!flat || flat == g_playerFlat) return false;

	unsigned entries, n;
	if(!FlatArray(flat, &entries, &n) || !ReadableMem(entries, n * 0x78)) return false;

	int map[kSceneMaxBones];
	const unsigned bound = MapBonesByName(entries, n, map);
	if(bound < 40) { _MESSAGE("follower %d: only %u bones matched - not binding", slot, bound); return false; }

	FolTarget & f = g_fol[slot];
	for(int spin = 0; spin < 200 && InterlockedCompareExchange(&f.busy, 1, 0) != 0; ++spin) Sleep(1);
	f.on = 0;
	f.bound = false;
	for(int b = 0; b < g_boneCount; ++b)
	{
		f.boneEntry[b] = map[b]; f.boneNode[b] = 0; f.writtenValid[b] = false;
		if(map[b] < 0) continue;
		const unsigned node = *(const unsigned *)(entries + (unsigned)map[b] * 0x78 + 0x70);
		if(node && !ReadableMem(node, 0x58)) { f.boneEntry[b] = -1; continue; }
		f.boneNode[b] = node;
	}
	f.actor = actor; f.root = root; f.flat = flat;
	f.bound = true;
	InterlockedExchange(&f.busy, 0);

	_MESSAGE("follower %d: skeleton bound - root %08X, flat table %08X, %u of %d MISL bones", slot, root, flat, bound, (int)g_boneCount);
	return true;
}

void SceneHooksUnbindFollower(int slot)
{
	if(slot < 0 || slot > 2) return;
	FolTarget & f = g_fol[slot];
	for(int spin = 0; spin < 200 && InterlockedCompareExchange(&f.busy, 1, 0) != 0; ++spin) Sleep(1);
	f.on = 0; f.bound = false; f.flat = 0; f.actor = 0;
	InterlockedExchange(&f.busy, 0);
}

void SceneHooksFollowerPose(int slot, bool on)
{
	if(slot < 0 || slot > 2) return;
	if(!on) for(int b = 0; b < g_boneCount; ++b) g_fol[slot].writtenValid[b] = false;
	g_fol[slot].on = on ? 1 : 0;
}

bool SceneHooksFollowerBound(int slot)
{
	return slot >= 0 && slot <= 2 && g_fol[slot].bound;
}






