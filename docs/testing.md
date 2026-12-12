# Testing

## Vulkan ray tracing and DLSS inputs

`make test-ray-query` runs without a window or game files on Windows and Linux. It checks Vulkan ray
queries including bounded secondary rays, the D16 depth-map merge and, on GPUs with transform feedback, a translated vertex shader
feeding indexed triangles directly into a bottom-level acceleration structure. It then rasterizes and
traces the same triangles for every cull mode, front face and a few depth biases
(`tools/test_rt_facing.c`) and checks that both maps cover the same texels and that a hit is never
nearer than the rasterizer's depth.

Ray-traced shadows are the Graphics setting `raytraced_shadows` (launcher: Graphics, Ray tracing).
`LARECOMP_RT_SHADOWS=1` or `0` overrides it. In the 900 × 900 depth pass observed in Kirby 1.0.0
(or that map scaled by the Shadows setting), the pass captures opaque triangle lists, indexed or
not, one-sided or two-sided, after the game's vertex shader and traces along the light's depth axis.
One-sided draws are culled as the rasterizer culls them (one BLAS per cull group), and each hit
gets its draw's depth bias. Only nearer ray hits update the D16 shadow map: alpha-tested casters
(leaves, grass) and other unsupported draws keep their raster depth. The game's shadow filtering
and lighting use the resulting map through their existing shaders.

**Soft ray-traced shadows** (`soft_rt_shadows`, off by default) requires ray-traced shadows. Three
verified Kirby 1.0.0 lighting shaders reuse the existing light-space receiver coordinates and trace
13 samples across a directional light's disk. The penumbra depends on the distance from the blocker
to the receiver. The disk pattern is fixed across frames. The original lighting calculation supplies
the fallback on draws without a matching shadow map or acceleration structure and retains the game's
distance fade. Raster-only casters can still contribute via the original comparison.

The headless test checks a clear contact edge and fractional visibility at a more distant receiver.
For an in-game comparison, use the same camera and resolution with both shadow options on, then turn
off the soft option. In a stage, F8 in the diagnostic build logs `[rt-lighting]` for the draws
using the new shader. Compare the GPU frame time with DLSS in the same mode for both runs.

**Ray-traced indirect lighting** (`rt_indirect`) and **Ray-traced reflections** (`rt_reflections`)
can be enabled separately under Graphics, Ray tracing. Both use the opaque geometry captured by the
ray-traced shadows option. The verified Kirby 1.0.0 deferred lighting shader traces three diffuse
rays or one reflection ray on glossy surfaces and checks each hit against the current frame's view
depth. It approximates the hit's radiance from the material, sun, shadow map and diffuse probe. The
game's environment probes supply the contribution where the hit leaves the captured lighting volume
or lacks a visible material sample. The lighting stays on the deferred 3D surfaces.

The headless test checks the closest secondary hit, non-unit ray directions and misses beyond the ray
limit or light volume. It also checks DLSS viewport remapping with an offset source, object and camera
motion, depth and the HUD mask on GPUs with extended storage image formats.

`LARECOMP_COPY_TRACE=hotkey` records draw state and texture subresources on F8. Press it in a stage
to get `[ct]` entries plus a `[rt-shadows]` entry for the merge: the traced two-sided and one-sided
draws, the capture's fill, and the draws that kept raster depth with the reason (alpha-test,
topology, state, no-free-varying, shader-building, busy, capture-full). With the setting off the
Vulkan backend uses its normal path. `LARECOMP_GPUPROF_AT=<frame>` lists the pass's GPU time in
`rt-shadows:` rows (capture clear, BLAS + TLAS builds, trace). On an RTX 3080 in Level1/Stage1 at
1080p that was about 1.25 ms a frame for 170 traced draws (410k captured vertices).

Two kinds of checks, split by one rule: **CI never sees the game.** The repo holds none, and the project never
distributes it. So CI runs only what needs no game files and no GPU. What needs the player's own extracted files runs
on a PC with one command.

## What CI checks

`.github/workflows/ci.yml` runs on every pull request and every push to `main`, on GitHub-hosted Windows. The checks
live in `tools/ci/run.sh`, so a PC runs the same thing with `make ci-test`.

| Job | Checks |
|---|---|
| `runtime` | The runtime builds (`build/ForgottenLandRecomp.exe`, MSYS2 UCRT64). LAS Recomp's game-free tests: build cache, process handling, delete guard, data move, movie extractor, kernel condition variable, rumble, active pad, Vulkan fence, validation, overlay and sync-error regressions (simulated, no driver), guest heap, thread stack, lazy commit, SIMD rounding, settings, pacing, LED, crash dialog. This repo's tests of the command memory spill and the audio effects. The shader translator's fuzz run and its output through `glslc` and `spirv-val`. The find-game test on synthetic dumps. |
| `linux` | The Linux build ([linux.md](linux.md)), in the container of `tools/linux/Containerfile` on an Ubuntu runner: the dependencies (SDL3, the LGPL FFmpeg with its decoders checked, shaderc), the runtime, the game-free tests that run on Linux (`tools/ci/run.sh build engine`; the Windows-only ones and the ones that need `glslc` or `spirv-val` are SKIP), and the AppImage, kept as a workflow artifact for seven days. Nothing in it plays the game. |
| `launcher` | `cargo test --locked` in `launcher/src-tauri`, `node --test` in `launcher`. |
| `repo` | No game data in the tree (`tools/ci/no_game_data.sh`: Switch game extensions, `romfs/` `exefs/` `generated/`, `lasgame.*`, keys, any file over 1 MiB outside `third_party/`). The upstream sync tool's test. The generator's `--dyn-base` test. The issue bot's and the shader collector's tests on synthetic log text (`tools/test_log_triage.py`, `tools/test_shader_collect.py`, see [issue-triage.md](issue-triage.md)). The self-test of every `tools/verify/*.py` that has a `--self-test` flag, and of `tools/check_game_identity.py` once it has one. |

Checks that cannot run yet show as `PENDING`, ones that cannot run on Windows as `SKIP`, and ones known to fail in the
tree as `XFAIL`, each with its reason, in the summary at the end of the log. The reasons are in `tools/ci/run.sh`.

Run it:

```sh
make ci-test            # builds, then runs the engine and repo suites
bash tools/ci/run.sh engine repo     # the suites alone (build, engine, repo); needs the runtime built
```

In Windows, run these in an MSYS2 UCRT64 shell (the README's "Build from source"), with Python packages
`capstone==5.0.9 unicorn==2.1.4 lz4==4.4.5` for the `repo` suite. `PY=<python>` picks the interpreter.

## What `make verify` checks

```sh
make verify GAME=<folder holding exefs/ and romfs/>
```

Runs `tools/ci/verify.sh`. Output goes to `<folder>/../verify-out`, outside the repo, because it describes the game.
A check whose tool is not in `tools/verify/` yet prints `not yet`; the run goes on, and the exit code is 1 until every
check has run and passed.

| Check | Proves | Tool |
|---|---|---|
| Generator gate | Every instruction lifts, every branch target resolves | `tools/verify/gen_gate.py` |
| Service check | Every service the game names is implemented | `tools/verify/service_check.py` |
| Asset decode | Every RomFS file reads, every movie and sound decodes | `tools/verify/asset_check.py` |
| Shader sweep | Every shader translates, validates and builds a pipeline on this PC's driver | `tools/verify/shader_sweep.sh` |
| Stage tour | Every stage loads and renders without errors | `tools/verify/stage_tour.sh` |
| Regressions | The opening ends by itself and the game goes on, the whole shader cache loads at a restart, no run loses the GPU | `tools/verify/regressions.sh` |

## Stutter on a first visit

The stage tour passes with any amount of stutter, so a change that touches shader builds or frame holds is also
compared on a cold cache, the way a player's first run sees it:

```sh
rm -rf <work>/cache    # the shader caches
KEY=$((RANDOM * 32768 + RANDOM + 2))
# the launcher's prepare step: the game started hidden, every shader of the game files prepared, then it exits
LARECOMP_VK_COLD=$KEY LARECOMP_HIDDEN=1 LARECOMP_NO_USER_INPUT=1 LARECOMP_SHADER_PREP=1 LARECOMP_SHADER_PREBUILD=1 \
    LARECOMP_SHADER_PREP_EXIT=1 <work>/build/ForgottenLandRecomp.exe extracted --play
LARECOMP_VK_COLD=$KEY TOUR_ONLY='^(Level1/Stage2|CstageFire/Stage01|Level2/Stage1)/' WORK=<work> \
    bash tools/verify/stage_tour.sh <game folder> <out>
python tools/verify/hold_stats.py <out>
```

`LARECOMP_VK_COLD=<n>` makes every pipeline new to the driver, as on a player's first run; the prepare process and the
play process must have the same number. Test the two processes, as the launcher runs them: a single process, or a
prepare step that is killed, hides misses. `hold_stats.py` prints the frames held (what a player feels as stutter),
those of 50 ms or more and the area-entry bursts. Each `[vk] frame held` log line says what the wait was for (shaders
translated, compiled, pipelines built).
0.3.2 measured on an RTX 3050 Laptop, first stage: holds of 50 ms or more 52 -> 9, the longest 1.4 s -> 0.13 s.

## Shaders prepared before play, from any launcher

`--play` prepares the shaders itself when the stamp (`cache/shaders-prepared.txt`, [launcher-runtime-contract.md](launcher-runtime-contract.md))
does not match this runtime, game code, shipped list, mods and GPU driver. The rule is `tools/test_shader_stamp.c`
(`make ci-test`, no game). End to end, on a copy of the work folder, hidden and muted, the way a player's start does it
(no `LARECOMP_NO_LAUNCHER`, which marks a test run and skips the check):

```sh
export LARECOMP_NO_AUDIO=1 LARECOMP_HIDDEN=1
<work>/build/ForgottenLandRecomp.exe --shaders-status           # prepare none
<work>/build/ForgottenLandRecomp.exe extracted --play           # log: "[shader] not prepared ... (none)", "[shader] preparing: N%", stamp written, then the game boots
<work>/build/ForgottenLandRecomp.exe --shaders-status           # ready
<work>/build/ForgottenLandRecomp.exe extracted --play           # no "preparing" lines: boots at once
sed -i 's/^gpu .*/gpu another driver/' <work>/cache/shaders-prepared.txt   # a driver change, as the stamp sees it
<work>/build/ForgottenLandRecomp.exe --shaders-status           # prepare gpu
```

## What no check proves

That the game can be finished. The checks show that every stage's code, data and shaders work and that no known
failure class is left. Bosses, unlocks and the ending need people to play them: release a testing build first.

## Not done: a self-hosted runner

A runner on the PC that holds the game could run the `make verify` checks on every pull request. This repo is public,
and a pull request from a fork runs its own workflow code on that runner, so on that PC and next to the game. It
stays off. If it is ever wanted, run it only for pushes to this repo's own branches, with approval required for all
outside collaborators (Settings, Actions), and not on the PC the player uses.
