# MISLMotion LE

New, standalone SKSE plugin for Skyrim Legendary Edition (1.9.32.0 / SKSE 1.7.3). The plugin reads `MISMotionMatching.misl` directly. It does not load or call the MISLocomotion SE DLL, and it has no runtime dependency on FreeClimb LE. FreeClimb LE is a technical reference for LE skeleton and Havok access only.

## Current phase: direct catalog reader

When SKSE sends `DataLoaded`, the plugin starts a background read-only inspection of:

`Data\SKSE\Plugins\MISMotionMatching.misl`

It validates the MISL v1 header and section ranges, reads only the `META` catalog, and logs the clip count plus `FLAG` sample count and `FEAT` section size. It does not load the large pose/feature arrays, alter the player skeleton, or change movement. The `.misl` file is deliberately not included in this repository; install the user's separate MISL resource package in the test profile.

Log:

`Documents\My Games\Skyrim\SKSE\MISLMotionLE.log`

## Build in GitHub Actions

1. Keep this repository private while permission for the animation resource is pending.
2. Upload these source files to a new repository.
3. Open **Actions** → **Build MISLMotion LE (Skyrim LE Win32)** → **Run workflow**.
4. Download the `resultado` artifact and inspect `build.log` if the build fails.
5. In a separate Skyrim LE test profile, install `MISLMotionLE.dll` under `Data\SKSE\Plugins\` and the MISL resource at the path above.

The workflow fetches the SKSE 1.7.3 source and builds the DLL as Win32. The animation database stays outside GitHub.

## Planned stages

1. Confirm direct MISL catalog and section parsing in the LE process.
2. Decode the `FEAT` channel layout and match metadata entry ranges/successors.
3. Implement ground locomotion transitions: idle/start/loop/turn/brake/stop and gait changes.
4. Add jump start/fall/landing sequences and speed/trajectory matching.
5. Add LE environment reads for hurdle/vault decisions.

Each later stage should be measured against in-game transitions before adding more behavior. The original MISL runtime algorithm is not included as source in the resource file, so matching must be reconstructed from the available catalog/features and observed behavior.
