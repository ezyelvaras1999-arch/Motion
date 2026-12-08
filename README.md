# MISLMotion LE

New, standalone SKSE plugin for Skyrim Legendary Edition (1.9.32.0 / SKSE 1.7.3). The plugin reads `MISMotionMatching.misl` directly. It does not load or call the MISLocomotion SE DLL. FreeClimb LE supplied the separately licensed skeleton-pose hook code and LE layout reference; the plugin has no required FreeClimb runtime dependency.

## Current phase: KHA-OS controls and ground locomotion

When SKSE sends `DataLoaded`, the plugin starts a background read-only inspection of:

`Data\SKSE\Plugins\MISMotionMatching.misl`

It reads the MISL v1 container and loads neutral walk/run start and loop clips for eight directions, plus available sprint clips and forward gait transitions. It decodes AUXQ/OUTQ/OUTT to the LE 99-bone pose and applies the selected pose to the player skeleton. The KHA-OS v2 panel controls four groups (Idle, Walk, Run, Sprint), phase playback speed/duration, and direction crossfade. The `.misl` file is not included in this repository; install the separate MISL resource in the test profile.

The panel is opened from KHA-OS. Groups default to enabled. Walk/Run/Sprint Start and Loop settings affect playback. Sprint requires Shift plus Skyrim's sprint flag, uses available forward/forward-diagonal MISL Sprint clips, and falls back to Run clips in unsupported directions. The sprint flag alone cannot switch a normal Run into Sprint. Forward Walk/Run-to-Sprint transition clips are also used. Idle/turns and Stop settings are saved but do not affect playback until those states are implemented. The smoothing control crossfades skeleton poses; it does not change actor yaw controlled by COEUS/TDM. The installable package includes a default `Data\SKSE\Plugins\MISLMotionLE.ini`; KHA-OS reads and writes the profile's virtual Data copy, which may be routed to MO2 Overwrite.

When FreeRun LE is installed, the plugin reads the graph variable `SkyParkourSliding` and releases its pose while FreeRun controls a slide. The log also reports the player skeleton's core pelvis/spine/leg entry and scene-node bindings. **82/99 bound bones is the expected maximum for this rig**: 17 engine-owned entries are deliberately excluded.

The current test log shows a 642-entry flattened skeleton and successful name matches for the core bones. The update pass then found that the scene-node pointers had changed since the initial binding and rejected the pose. The plugin now refreshes those pointers, or remaps the entries by canonical bone name, during the player update before applying the pose. This supports extended rigs such as XP32MSE/XPMSE without assuming fixed entry numbers. `pose pass:` reports if remapping still fails.

Log:

`Documents\My Games\Skyrim\SKSE\MISLMotionLE.log`

During play, look for `MISL state`, `MISL handoff` and `pose:` lines. The handoff should report `FreeRun.SkyParkourSliding=read/1` during a slide. The `pose:` line reports how many pose passes the scene update applied and whether the engine overwrote them afterward. For KHA-OS, the log now records each stage from API query and host attach through the first open render frame and successful Direct3D draw, so a blank panel can be traced to the callback, viewport, atlas, or draw call.

The current diagnostic build writes one `MISL retarget probe:` line per core bone the first time a pose is applied. Each line records the live LE transform at that moment, the MISL reference rest transform, and the sampled animation transform. For a useful capture, load a normal third-person save, stand still briefly, move forward for a moment, then stop. Share the resulting log together with whether the pose looked wrong while standing, moving, or both.

The LE flag masks distinguish walking (`0x80`) from running (`0x40`): the plugin maps each flag directly to its matching MISL group, gives Running priority if both are set, and uses Walk if neither is set. Sprint requires Shift plus Skyrim's sprint flag and uses the available forward/forward-diagonal MISL Sprint clips; unsupported directions fall back to Run. When directional input ends, the pose fades to the vanilla animation graph; catalog stop clips are disabled because this phase does not yet measure actor velocity to synchronize them.

## Build in GitHub Actions

1. Keep this repository private for the experimental backport. The author replied “Of course” to the request to try; confirm release/redistribution separately before publishing animation-derived files.
2. Upload these source files to a new repository.
3. Open **Actions** → **Build MISLMotion LE (Skyrim LE Win32)** → **Run workflow**.
4. Download the `MISLMotionLE-Phase3-LE` artifact. It contains `MISLMotionLE-Phase3-LE.zip` for MO2 plus `build.log` and `info.txt`.
5. In a separate Skyrim LE test profile, install the ZIP through MO2 and enable the separate MISL resource at the path above.

The workflow fetches the SKSE 1.7.3 source and builds the DLL as Win32. The animation database stays outside GitHub.

## Current limits and next stages

1. Validate the menu controls, directional starts/loops and crossfade in game.
2. Add idle/turn clips and velocity-aware stops/transitions; expand sprint coverage where matching clips exist.
3. Only after validating the ground phase, consider jump/fall/landing.
4. Consider LE environment reads for hurdle/vault only in a later, separately profiled phase.

Each later stage should be measured against in-game transitions before adding more behavior. The original MISL runtime algorithm is not included as source in the resource file, so matching must be reconstructed from the available catalog/features and observed behavior.

See [GROUND-LOCOMOTION-PHASE2.md](GROUND-LOCOMOTION-PHASE2.md) for scope and the in-game test list, and [COMPATIBILITY-HANDOFFS.md](COMPATIBILITY-HANDOFFS.md) for the optional FreeClimb/SoftTarget handoff APIs. This is a first ground-playback prototype; it does not reproduce the complete SE motion-matching runtime.
