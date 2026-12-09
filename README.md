# MISLMotion LE

New, standalone SKSE plugin for Skyrim Legendary Edition (1.9.32.0 / SKSE 1.7.3). The plugin reads `MISMotionMatching.misl` directly. It does not load or call the MISLocomotion SE DLL. FreeClimb LE supplied the separately licensed skeleton-pose hook code and LE layout reference; the plugin has no required FreeClimb runtime dependency.

## Current phase: KHA-OS controls and ground locomotion

When SKSE sends `DataLoaded`, the plugin starts a background read-only inspection of:

`Data\SKSE\Plugins\MISMotionMatching.misl`

It reads the MISL v1 container and loads neutral walk/run start and loop clips for eight directions, plus available sprint clips and forward gait transitions. It decodes AUXQ/OUTQ/OUTT to the LE 99-bone pose and applies the selected pose to the player skeleton. KHA-OS controls group enablement, phase speed, per-phase/per-direction clip range trimming, the optional base Walk gait and direction crossfade. The `.misl` file is not included in this repository; install the separate MISL resource in the test profile.

The panel is opened from KHA-OS. Default mapping is WASD = MISL Run (jog), Shift+WASD = MISL Sprint. An explicit `Base gait` switch lets the player select MISL Walk for unshifted movement; the Skyrim Walk/Run flags do not choose the gait. Clip playback uses the sample rate in the MISL metadata multiplied by the phase speed control; it does not force clips into a made-up duration. Each phase and direction has a trim toggle and start/end percentages (0–100) that crop its usable frame range. The supplied MISL currently has Sprint loops only for forward and forward diagonals; missing Sprint directions return to Skyrim's graph. Start-to-loop uses a minimum pose blend of 300 ms. KHA-OS can save settings, close with X/Escape, drag and resize the main panel. Its live monitor is a separate window state; closing/detaching the settings panel does not clear it. Rendering still depends on the KHA-OS host continuing to send `RenderFrame` callbacks. Idle/turns and Stop playback are not yet implemented. The smoothing control blends skeleton poses; it does not change actor yaw controlled by COEUS/TDM. The installable package includes `Data\SKSE\Plugins\MISLMotionLE.ini`.

For The Ultimate Dodge Mod (TUDM), `[Compatibility] TUDMAltHandoff=1` watches the configured Alt key and releases the MISL pose for `TUDMAltHandoffMs` (default 850 ms), allowing TUDM's behavior animation to play. This is a configurable key-triggered timed handoff for the user's Alt binding, not a read of an internal TUDM graph variable. Change the duration in the INI if the dodge animation in the profile is longer or shorter.

When FreeRun LE is installed, the plugin reads the graph variable `SkyParkourSliding` and releases its pose while FreeRun controls a slide. The log also reports the player skeleton's core pelvis/spine/leg entry and scene-node bindings. **82/99 bound bones is the expected maximum for this rig**: 17 engine-owned entries are deliberately excluded.

The current test log shows a 642-entry flattened skeleton and successful name matches for the core bones. The update pass then found that the scene-node pointers had changed since the initial binding and rejected the pose. The plugin now refreshes those pointers, or remaps the entries by canonical bone name, during the player update before applying the pose. This supports extended rigs such as XP32MSE/XPMSE without assuming fixed entry numbers. `pose pass:` reports if remapping still fails.

Log:

`Documents\My Games\Skyrim\SKSE\MISLMotionLE.log`

During play, look for `MISL state`, `MISL handoff` and `pose:` lines. The handoff should report `FreeRun.SkyParkourSliding=read/1` during a slide. The `pose:` line reports how many pose passes the scene update applied and whether the engine overwrote them afterward. For KHA-OS, the log now records each stage from API query and host attach through the first open render frame and successful Direct3D draw, so a blank panel can be traced to the callback, viewport, atlas, or draw call.

The current diagnostic build writes one `MISL retarget probe:` line per core bone the first time a pose is applied. Each line records the live LE transform at that moment, the MISL reference rest transform, and the sampled animation transform. For a useful capture, load a normal third-person save, stand still briefly, move forward for a moment, then stop. Share the resulting log together with whether the pose looked wrong while standing, moving, or both.

The LE log can show `walkBit=1` during ordinary WASD movement; this is why gait selection no longer uses the Walking/Running flags. Shift is read as the explicit user Sprint input. When a Sprint direction has no authored MISL loop, the pose fades to Skyrim's animation graph. When directional input ends, the pose also fades to the vanilla graph; catalog stop clips are disabled because this phase does not yet measure actor velocity to synchronize them.

## Build in GitHub Actions

1. Keep this repository private for the experimental backport. The author replied “Of course” to the request to try; confirm release/redistribution separately before publishing animation-derived files.
2. Upload these source files to a new repository.
3. Open **Actions** → **Build MISLMotion LE (Skyrim LE Win32)** → **Run workflow**.
4. Download the `MISLMotionLE-Phase4-LE` artifact. It contains `MISLMotionLE-Phase4-LE.zip` for MO2 plus `build.log` and `info.txt`.
5. In a separate Skyrim LE test profile, install the ZIP through MO2 and enable the separate MISL resource at the path above.

The workflow fetches the SKSE 1.7.3 source and builds the DLL as Win32. The animation database stays outside GitHub.

## Current limits and next stages

1. Validate the menu controls, directional starts/loops and crossfade in game.
2. Add idle/turn clips and velocity-aware stops/transitions; expand sprint coverage where matching clips exist.
3. Only after validating the ground phase, consider jump/fall/landing.
4. Consider LE environment reads for hurdle/vault only in a later, separately profiled phase.

Each later stage should be measured against in-game transitions before adding more behavior. The original MISL runtime algorithm is not included as source in the resource file, so matching must be reconstructed from the available catalog/features and observed behavior.

See [GROUND-LOCOMOTION-PHASE2.md](GROUND-LOCOMOTION-PHASE2.md) for scope and the in-game test list, and [COMPATIBILITY-HANDOFFS.md](COMPATIBILITY-HANDOFFS.md) for the optional FreeClimb/SoftTarget handoff APIs. This is a first ground-playback prototype; it does not reproduce the complete SE motion-matching runtime.
