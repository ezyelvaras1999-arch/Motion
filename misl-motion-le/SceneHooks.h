// FreeClimb LE - wall climbing for Skyrim Legendary Edition.
// Copyright (c) 2026 Ezyel. Port of FreeClimb by Epsilona (Copyright (c) 2026 Epsilona), used with the author's permission.
// SPDX-License-Identifier: GPL-3.0-only
//
// SceneHooks.h - interceptadores na atualizacao da cena + motor de pose com Inertialization e COM physics.
#pragma once

enum { kSceneMaxBones = 160 };

void InstallSceneHooks();
void SceneHooksSetTarget(unsigned root, unsigned flat);
void SceneHooksStartReport();

void SceneHooksConfigure(int poseMode, float entryBlend, float exitBlend);
void SceneHooksSetExitBlend(float seconds);
void SceneHooksSetInertialHalfLife(float seconds);
void SceneHooksSetBodyPhysics(float leanPitchRad, float leanRollRad, float bodyYawOffsetRad);
void SceneHooksSetFootPhysics(float comDropUnits, float anklePitchRad, float footCompression, float groundSpeedRatio);
void SceneHooksGetFootDiag(float * fkComCorrZ, float * comToSpineYawDeg);

void SceneHooksBindBones(const int * entryIndex);
bool SceneHooksConfigureBoneCatalog(int boneCount, const char * const * names, const float * restPose);

// Entrega a pose final (126 * 10 floats). Se discontinuity=true (ou key muda), o inertializador
// captura o delta exato de posicao/rotacao e velocidade e amortece com mola critica (blend_half_life).
void SceneHooksSetPose(bool active, const float * pose, int key, float blendSeconds, bool discontinuity = false);

bool SceneHooksIsPlaying();
bool SceneHooksPoseRequested();
int SceneHooksPoseMode();
bool SceneHooksPoseFaulted();

bool SceneHooksRootForward(float * x, float * y);

typedef void (*SceneTickCallback)();
void SceneHooksSetTick(SceneTickCallback cb);

bool SceneHooksRefreshTarget();
void SceneHooksStartPoseTest();
int SceneHooksBoundBones();

bool SceneHooksBindFollower(int slot, void * actor);
void SceneHooksUnbindFollower(int slot);
void SceneHooksFollowerPose(int slot, bool on);
bool SceneHooksFollowerBound(int slot);
