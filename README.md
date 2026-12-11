# MISLMotion LE

New, standalone SKSE plugin for Skyrim Legendary Edition (1.9.32.0 / SKSE 1.7.3). The plugin reads `MISMotionMatching.misl` directly. It does not load or call the MISLocomotion SE DLL. FreeClimb LE supplied the separately licensed skeleton-pose hook code and LE layout reference; the plugin has no required FreeClimb runtime dependency.

## Current phase: 8.5 — full frame playback, native root and feature-guided continuity

Phase 8.5 uses every sample in each clip's `frame_range` and derives sample rate from the complete frame range plus `playback_duration`. The Editor's Run F is 2.500 s across 140 frames; the old 76-frame `loop_range` shortened it to about 1.35 s. `loop_range` no longer limits playback. Root and COM stay under Skyrim's vanilla movement control. FLAG, YAWR and the 27 FEAT values are decoded per sample and used only as low-weight continuity evidence when selecting a matching transition frame; Editor phase and foot-contact signals remain primary. No bit or feature column is assigned assumed contact, rotation, velocity or IK semantics. This first attempt does not add foot locking or terrain IK.

When SKSE sends `DataLoaded`, the plugin starts a background read-only inspection of:

`Data\SKSE\Plugins\MISMotionMatching.misl`

It reads the MISL v1 container and loads neutral walk/run start and loop clips for eight directions, plus available sprint clips and forward gait transitions. It decodes AUXQ/OUTQ/OUTT into all 126 MISL catalog bones. The 99 known LE bone names remain in their validated order; the other catalog nodes are appended and mapped by name against the live rig. Names absent from a given rig are skipped safely, and the log reports catalog bones actually bound. KHA-OS controls group enablement, phase speed, one shared clip-range slider per group/phase and the optional base Walk gait. Direction smoothing now defaults to zero. The `.misl` file is not included in this repository; install the separate MISL resource in the test profile.

The panel is opened from KHA-OS. Default mapping is WASD = MISL Run (jog), Shift+WASD = MISL Sprint. Keyboard WASD has priority over Skyrim actor flags; after keyboard input, a short release gate prevents stale flags from selecting a diagonal clip. Actor flags remain the gamepad fallback. An explicit `Base gait` switch chooses MISL Walk for unshifted movement. Start/Stop/Transition clips use their authored sample rate times the editable phase multiplier; trimming a one-shot phase plays only the selected frames at that rate, so a 50% Start becomes half as long and enters the next phase sooner. Loop clips load their complete `frame_range` to match the animation editor's full native timeline; `loop_range` is a shorter motion-matching window and caused a 1.35s in-game Run loop where the editor showed 2.50s. The Loop speed remains editable and defaults to 1.00x. Trimming selects only the chosen frames and keeps the sample rate; a 50% loop therefore runs half as long before repeating. Moving either Trim handle activates Trim automatically. The monitor shows the active clip, base and effective duration, speed and trim range. Keyboard navigation is Tab for speed/start/end/smooth, Left/Right or A/D to adjust, Up/Down or W/S to change phase, PageUp/PageDown to change group, number keys 1-4 to select a group, E to toggle that group, Enter to toggle Trim, F5 to save and Escape to close. Mapped editor keys are consumed while the panel is open. Unmapped game controls pass through. The UI lock now permits same-thread reentry during Direct3D callbacks. Start/Transition uses a fixed phase crossfade. When set above zero, direction smoothing advances through adjacent 45-degree direction clips during loop movement (for example F -> FR -> R), with a separate blend time per direction step; the default is now zero. The live monitor is a separate topmost Win32 window with its own message/timer loop, opened from the KHA-OS panel; it survives panel close and KHA-OS detaching. The main panel can be dragged/resized. Idle/turns and Stop playback are not yet implemented. The smoothing control does not change actor yaw controlled by COEUS/TDM. The installable package includes `Data\SKSE\Plugins\MISLMotionLE.ini`.

Phase 7.2 keeps the KHA-OS panel open across gaps in host rendering. The menu reads keyboard state during render callbacks because the host's window-message callback does not reliably forward keys. Its phase rows show the MISL clip ID for the selected gait and direction. The independent monitor adds a live elapsed/clip-duration readout and progress bar; this reports the plugin's sampling clock and can be compared with when the foot pattern visibly repeats.

For The Ultimate Dodge Mod (TUDM), `[Compatibility] TUDMAltHandoff=1` watches the configured Alt key and releases the MISL pose for `TUDMAltHandoffMs` (default 850 ms), allowing TUDM's behavior animation to play. This is a configurable key-triggered timed handoff for the user's Alt binding, not a read of an internal TUDM graph variable. Change the duration in the INI if the dodge animation in the profile is longer or shorter.

When FreeRun LE is installed, the plugin reads the graph variable `SkyParkourSliding` and releases its pose while FreeRun controls a slide. Phase 7.2 expands pose buffers to the 126 MISL catalog bones, keeps the previously validated 99 LE names in order, appends the other 27 catalog nodes, and binds all names found in the live flattened skeleton. Names missing from the active rig are skipped. Compare the bound count on vanilla LE and XP32MSE/XPMSE; a larger rig may expose more of the MISL catalog, but this build does not create missing scene nodes.

The previous Phase 6 log showed a 642-entry flattened skeleton, 82 of 99 known bones bound, and repeated successful pose passes with no engine overwrite. Phase 7.2 expands the pose buffer and reports the number of the 126 catalog bones that bind by name. It also logs each measured Run Loop cycle so the configured 2.50-second timing can be compared with what appears in-game. The body-to-skeleton application is active in that test; the visible direction error is consistent with the actor flags reporting lateral input together with W/S. The plugin now gives direct keyboard WASD state priority and logs `dirSource=WASD` or `dirSource=actor-flags` to show which source selected the clip. The name-based refresh continues to support extended rigs such as XP32MSE/XPMSE without assuming fixed entry numbers.

Log:

`Documents\My Games\Skyrim\SKSE\MISLMotionLE.log`

During play, look for `MISL state`, `MISL handoff` and `pose:` lines. The handoff should report `FreeRun.SkyParkourSliding=read/1` during a slide. The `pose:` line reports how many pose passes the scene update applied and whether the engine overwrote them afterward. For KHA-OS, the log now records each stage from API query and host attach through the first open render frame and successful Direct3D draw, so a blank panel can be traced to the callback, viewport, atlas, or draw call.

The current diagnostic build writes one `MISL retarget probe:` line per core bone the first time a pose is applied. Each line records the live LE transform at that moment, the MISL reference rest transform, and the sampled animation transform. For a useful capture, load a normal third-person save, stand still briefly, move forward for a moment, then stop. Share the resulting log together with whether the pose looked wrong while standing, moving, or both.

The LE log can show `walkBit=1` during ordinary WASD movement; this is why gait selection no longer uses the Walking/Running flags. Shift is read as the explicit user Sprint input. When a Sprint direction has no authored MISL loop, the pose fades to Skyrim's animation graph. When directional input ends, the pose also fades to the vanilla graph; catalog stop clips are disabled because this phase does not yet measure actor velocity to synchronize them.

## Build in GitHub Actions

1. Keep this repository private for the experimental backport. The author replied “Of course” to the request to try; confirm release/redistribution separately before publishing animation-derived files.
2. Upload these source files to a new repository.
3. Open **Actions** → **Build MISLMotion LE Phase 8.5 (Skyrim LE Win32)** → **Run workflow**.
4. Download the `MISLMotionLE-Phase8.5-LE` artifact. It contains `MISLMotionLE-Phase8.5-LE.zip` for MO2 plus `build.log` and `info.txt`.
5. In a separate Skyrim LE test profile, install the ZIP through MO2 and enable the separate MISL resource at the path above.

The workflow fetches the SKSE 1.7.3 source and builds the DLL as Win32. The animation database stays outside GitHub.

## Current limits and next stages

1. The Phase 7.2 adapter now reads all 126 catalog entries and maps them by name. Validate the additional nodes on vanilla LE and XP32/XPMSE. A node absent from the active rig is skipped; adding a catalog transform does not create a NiNode.
2. The Phase 8.5 first attempt uses FLAG/YAWR/FEAT as low-weight continuity evidence when selecting a matching frame; Editor phase/contact signals remain primary. The data fields are profiled on load, but their physical semantics remain unknown. They do not write actor root transforms, foot contacts or IK.
3. Load catalog entries on demand and follow authored `usages`, entry ranges, chooser data and successors. The current player loads only a small set of neutral ground clips; the MISL resource catalog and its full transition/motion-matching graph are not reproduced yet.
4. Add idle/turn clips and velocity-aware stops/transitions; expand sprint coverage where matching clips exist. Validate the ground phase before considering jump/fall/landing, then profile environment reads for hurdle/vault separately.

Each later stage should be measured against in-game transitions before adding more behavior. The original MISL runtime algorithm is not included as source in the resource file, so matching must be reconstructed from the available catalog/features and observed behavior.

See [GROUND-LOCOMOTION-PHASE2.md](GROUND-LOCOMOTION-PHASE2.md) for scope and the in-game test list, and [COMPATIBILITY-HANDOFFS.md](COMPATIBILITY-HANDOFFS.md) for the optional FreeClimb/SoftTarget handoff APIs. This is a first ground-playback prototype; it does not reproduce the complete SE motion-matching runtime.






