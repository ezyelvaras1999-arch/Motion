# Handoffs opcionais entre mods

O MISLMotionLE descobre estas APIs por `GetProcAddress`; não faz link nem exige os outros plugins.

## FreeRun LE

Não precisa de exportação nem de alteração no FreeRun. A DLL consulta a variável de animação `SkyParkourSliding` no graph do jogador. Enquanto for verdadeira, liberta a pose MISL para o graph do jogo/FreeRun e regista a entrada e saída do handoff. Se a variável não existir no graph ativo, o log mostra `unavailable`; nesse caso o movimento continua sem handoff e o teste deve ser reportado.

## FreeClimb LE

Após `GameplayStatus` em `freeclimb-le/Gameplay.cpp`, acrescenta:

```cpp
extern "C" __declspec(dllexport) int FreeClimbLE_GetTraversalState()
{
    return (int)InterlockedCompareExchange(&g_state, 0, 0);
}
```

Acrescenta `FreeClimbLE_GetTraversalState` ao `freeclimb-le/exports.def`. Zero significa que FreeClimb está idle; qualquer outro valor significa que controla a travessia e a pose. Sem essa API, o MISLMotionLE regista o aviso mas mantém a locomoção no chão ativa. Para testar escalada em conjunto, recompila o FreeClimb com a exportação; para testar apenas o MISLMotionLE, desativa temporariamente o FreeClimb.

## SoftTarget LE / RaySense

Ao lado de `g_envFwdD` em `softtarget-le/SoftTargetLE.cpp`, acrescenta:

```cpp
volatile DWORD g_envFwdTick = 0;
```

Atualiza `g_envFwdTick = GetTickCount();` logo após atribuir `g_envFwdD` em `EnvGroupFwd`. Limpa-o junto com `g_envFwdD` quando os sensores são reiniciados. Dentro do `extern "C"` existente, acrescenta:

```cpp
int SoftTargetLE_GetParkourHandoff(float * distance, float * threshold)
{
    if (!distance || !threshold || !g_cfg.envProbe || InterlockedCompareExchange(&g_envDead, 0, 0)) return -1;
    const DWORD tick = g_envFwdTick;
    if (!tick || (DWORD)(GetTickCount() - tick) > 500) return -1;
    *distance = g_envFwdD;
    *threshold = g_cfg.obsMinDist;
    return g_envFwdD >= 0.0f && g_envFwdD < g_cfg.obsMinDist ? 1 : 0;
}
```

Acrescenta `SoftTargetLE_GetParkourHandoff` ao `softtarget-le/exports.def`. Retorno: 1 = obstáculo frontal dentro do limite reservado ao FreeRun; 0 = fora do limite; -1 = sensor desligado ou leitura antiga. O MISLMotionLE consulta-a só em avanço rápido para a frente. A sonda existente mantém a frequência/custo; o novo plugin apenas lê o valor em cache.

