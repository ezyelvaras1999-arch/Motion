// FreeClimb LE - wall climbing for Skyrim Legendary Edition.
// Copyright (c) 2026 Ezyel. Port of FreeClimb by Epsilona (Copyright (c) 2026 Epsilona), used with the author's permission.
// SPDX-License-Identifier: GPL-3.0-only
//
// This program is free software: you can redistribute it and/or modify it under the terms of the GNU General
// Public License, version 3, as published by the Free Software Foundation. It is distributed WITHOUT ANY
// WARRANTY; see the LICENSE file. Modified from the original FreeClimb: ported to Skyrim LE / SKSE 1.7.3 (2026).
// SceneHooks.h - passo 8: interceptadores de PASSAGEM nas funcoes de atualizacao da cena.
// Nao alteram nada: contam as chamadas e chamam a funcao original com os mesmos argumentos.
#pragma once

enum { kSceneMaxBones = 160 };

// Instala os 16 interceptadores (vtables de NiNode, BSFadeNode, BSFlattenedBoneTree, NiAVObject).
void InstallSceneHooks();

// Diz quais sao o no raiz e a tabela achatada do jogador (para contar so as chamadas dele).
void SceneHooksSetTarget(unsigned root, unsigned flat);

// Arranca uma thread que, durante ~40 s, regista no log quantas chamadas houve por segundo.
void SceneHooksStartReport();

// ---- passo 25: motor de pose novo ----
// Afinacoes: poseMode 1 = escrever os locais ANTES de cada passagem (como o original; padrao),
// 0 = escrever o mundo DEPOIS da passagem (modo antigo, so para comparar). entryBlend/exitBlend em segundos.
void SceneHooksConfigure(int poseMode, float entryBlend, float exitBlend);
void SceneHooksSetExitBlend(float seconds);

// Liga os ossos canonicos (99 posicoes: indice da entrada da tabela achatada, -1 = nenhuma).
void SceneHooksBindBones(const int * entryIndex);

// Configura a ordem do catalogo MISL usada nos buffers de pose. Ossos que
// nao existam no rig Skyrim atual permanecem sem ligacao e sao ignorados.
bool SceneHooksConfigureBoneCatalog(int boneCount, const char * const * names, const float * restPose);

// O jogo entrega, a cada atualizacao, a pose FINAL do catalogo x 10 floats (osso 0 = enquadramento do corpo).
// 'key' identifica o movimento: quando muda, faz-se uma fusao de 'blendSeconds' da pose anterior para a nova.
// active=false: a ultima pose desvanece-se para a do motor.
void SceneHooksSetPose(bool active, const float * pose990, int key, float blendSeconds);

bool SceneHooksIsPlaying();			// ha uma pose a ser aplicada (incluindo o desvanecimento)
bool SceneHooksPoseRequested();		// a logica de movimento pediu uma pose para este quadro
int SceneHooksPoseMode();			// modo efetivo de aplicação (1=locals antes, 0=world depois)
bool SceneHooksPoseFaulted();		// o esqueleto mudou por baixo de nos: o jogo deve largar a parede (le e limpa)

// Direcao para onde o corpo do jogador olha (plana, unitaria), lida da rotacao do no raiz.
bool SceneHooksRootForward(float * x, float * y);

// Chamada uma vez por quadro, na passagem "para baixo" do esqueleto do jogador (antes de a pose ser aplicada).
typedef void (*SceneTickCallback)();
void SceneHooksSetTick(SceneTickCallback cb);

// Volta a procurar a raiz e a tabela achatada do jogador e a ligar os ossos (o jogo reconstroi-o ao equipar, em combate, ao mudar de celula).
bool SceneHooksRefreshTarget();

// (mantida por compatibilidade; o teste de poses do passo 17 foi retirado)
void SceneHooksStartPoseTest();

// Quantos ossos do catalogo estao ligados ao esqueleto do jogador (para o menu).
int SceneHooksBoundBones();

// ---- seguidores: a pose do jogador aplicada ao esqueleto de outros atores (slots 0..2) ----
bool SceneHooksBindFollower(int slot, void * actor);	// procura a tabela achatada do ator e liga os ossos
void SceneHooksUnbindFollower(int slot);
void SceneHooksFollowerPose(int slot, bool on);		// aplicar (ou nao) a pose do jogador a este seguidor
bool SceneHooksFollowerBound(int slot);
