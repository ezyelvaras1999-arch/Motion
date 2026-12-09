# Fase 2 — protótipo de locomoção no chão

## Objetivo

Implementar a primeira reprodução de locomoção em terreno plano na DLL Skyrim LE. A DLL não depende do Core SE nem tem dependência de compilação em FreeClimb, FreeRun ou SoftTarget. Esta fase não inclui saltos, vault, escalada, parkour ou raycasts.

## O que esta compilação seleciona

- Ciclos de andar e correr, com clips específicos para 8 direções.
- Clips de início e de paragem quando estão presentes no catálogo.
- Sprint usa o grupo de corrida.
- Mudança de direção troca de ciclo com uma fusão curta.
- Idle, combate, armas desembainhadas, stealth, natação, morte/sentar e ar libertam a pose para o jogo.

Ainda não usa pivots dedicados, clips de mudança de marcha ou a busca de trajetória do runtime original. A duração das animações de início/paragem vem dos ranges no META; a velocidade física continua sob controlo do Skyrim. Este é o primeiro teste visual para validar a reprodução direta, não uma recriação completa do algoritmo Motion Matching.

## Leitura do MISL

O autor respondeu diretamente “Of course” ao pedido do utilizador para tentar o backport para Skyrim LE (07 Dec 2026), autorizando a tentativa experimental privada. Isso não confirma autorização para publicar ou redistribuir o `.misl` ou clips derivados; os dados continuam fora do GitHub, e a autorização para lançamento deve ser confirmada à parte.

O DLL lê os ranges selecionados do próprio MISL: decodifica AUXQ/OUTQ/OUTT para a pose canónica LE de 99 ossos. Não cria arquivos intermediários, não carrega FEAT e não lê arquivos em cada quadro. As poses selecionadas são carregadas uma vez num worker.

## Custo ambiental e compatibilidade

A locomoção no chão faz zero raycasts e não percorre o mundo. O custo dos sensores do SoftTarget/RaySense fica separado.

- **FreeClimb:** o DLL consulta opcionalmente `FreeClimbLE_GetTraversalState`. Cede a pose em cling, top-out, hop e catch e retoma em idle. Se a API não existir, o MISLMotionLE mantém o movimento no chão ativo e escreve um aviso; para validar este mod isoladamente, desativa temporariamente o FreeClimb. A exportação para coexistência está em [COMPATIBILITY-HANDOFFS.md](COMPATIBILITY-HANDOFFS.md).
- **FreeRun:** a DLL consulta `SkyParkourSliding` no animation graph e liberta a pose MISL enquanto o slide está ativo. Esta leitura não precisa de exportação do FreeRun nem adiciona sondas ambientais. A deteção de outros movimentos do FreeRun (vault, ledge, roll) ainda não faz parte desta fase.

A ausência de sondagens não garante sozinha a compatibilidade de pose: ambos os sistemas têm de ceder no momento correto. O teste deve confirmar a troca real do slide e verificar no log que a variável foi lida e que o MISL libertou a pose.

## Teste previsto

- Perfil separado de Skyrim LE; primeiro sem outros mods que alterem animação.
- Parado → andar → parar; parado → correr → parar.
- Testar frente, trás, lados, diagonais, inversões e mudanças entre andar/correr.
- Confirmar que arma, ataque, stealth, natação, morte/sentar e ar devolvem a pose ao Skyrim.
- Comparar FPS/CPU com o plugin desligado; a nova fase não deve acrescentar consultas ambientais.
- Repetir com FreeClimb usando a exportação opcional; depois testar a fronteira SoftTarget/FreeRun.

Um teste no chão não valida saltos, vault, parkour, leitura ambiental ou o algoritmo completo do mod SE. Também não prova que as sondagens ambientais sejam a causa dos problemas de desempenho relatados no SE.

