# NVIDIA DLSS (in progress)

DLSS Super Resolution for the Vulkan renderer on Windows with an NVIDIA RTX GPU: Graphics, Upscaler "NVIDIA DLSS" and
"DLSS mode" in the launcher and the in-game menu (`upscaler = dlss`, `dlss_mode = quality | balanced | performance |
ultra_performance | dlaa`). It needs `kfl_dlss.dll` and NVIDIA's `nvngx_dlss.dll` next to the game (built and copied
below; neither ships). Upscaler and mode changes apply during play when the bridge was available at startup;
installing the DLLs requires a restart. The mode sets the render size (two thirds, 58%, half, a
third of the display's, or all of it for DLAA); the Resolution and Dynamic resolution settings are set aside then.
Where DLSS can't run (no bridge, no RTX card, an old driver) the game uses the Resolution setting and AMD FSR 1.
`LARECOMP_DLSS=1` / `0` overrides the setting; with `1` the Resolution setting stays the render size (tests).

| Stage | What | State |
|---|---|---|
| 1 | `kfl_dlss.dll` bridge, NGX starts on the game's device, reports availability and render sizes | done |
| 2 | Sub-pixel jitter of the 3D passes; motion vectors from depth and the camera's movement; DLSS in the window step in place of SMAA and FSR 1 | done (`LARECOMP_DLSS=1`) |
| 3 | Motion vectors of objects that move of their own; the HUD jittered and still | done (`LARECOMP_DLSS=1`) |
| 4 | Launcher and in-game option with its modes, the render size from the mode, FSR 1 where it can't run | done |

## How stage 2 works (`runtime/nvn/vulkan/exec.c`, `dlss_*`)

Kirby 1.0.0 draws a frame as: the shadow map, the G-buffer pass (6 colour targets and the scene depth, D24S8), passes
on that depth (ambient occlusion, forward), bloom, the tonemap into an RGBA8 sRGB image, then the HUD into that image
with a depth of its own.

- **Jitter**: in a continuous DLSS scene the depth-tested 3D draws, except full-screen quads and two-triangle sprites,
  use a Halton (2, 3) viewport offset (32 phases). The HUD and the first frame after a fallback stay still.
- **Camera**: vertex uniform slot 3 of the G-buffer draws holds the projection (rows; OpenGL's clip space, near 0.1,
  far at infinity), then the view's three rows. Found with `LARECOMP_INTERP=measure LARECOMP_INTERP_DUMP=<frame>:<path>`,
  which writes every draw's uniform buffers: 808 of 1190 draws in Level1/Stage1 read that block.
- **Motion vectors** (`dlss_mv.c`): when the tonemap starts, a compute pass takes each pixel's depth through one
  matrix, previous projection x previous view x inverse view x inverse projection, to where the camera saw that point
  a frame before (RG16F, pixels).
- **Upscale**: the window step hands DLSS the game image, the scene depth and the motion vectors (LDR, motion vectors
  at render size). The scene viewport is mapped into the color input's resolution, scaling the motion and jitter with it.
  The mode follows the ratio of the image to its place in the window. A repaint can reuse the output of the same
  presented game frame. A new image without matching scene data uses spatial scaling and resets DLSS history.
  `LARECOMP_DLSS_JITTER_SIGN=-1` negates the jitter DLSS is told: on the test scene
  the background's sharpness fell from 18.8 to 13.1 (Laplacian deviation), so the content's own offset (+) is right.

In the original camera-only implementation, moving objects and the HUD inherited the scene motion. The object
capture and UI mask below handle these cases.

Measured on an RTX 3080 in Level1/Stage1 (scripted run, 640x360 -> 1280x720, Performance): every frame upscaled once
(1500 frames, none shown again, none left to FSR 1); edges (the gate's bars, the fence, Kirby's outline) close to the
native image where FSR 1 steps, textures (grass) softer than native. The log line `[dlss] ... RGBA8 sRGB draws without
depth` counts the tonemaps and why one got no motion vectors. The camera is in slot 3 of most G-buffer draws, not the
first: it is read from the first draw of the pass that has it.

## Why a bridge DLL

NVIDIA's NGX SDK ships its Windows library (`nvsdk_ngx_s.lib`) for MSVC. The runtime is built with MinGW clang, which
cannot link it. `tools/dlss_bridge/kfl_dlss.cpp` is built with MSVC instead and exports one function,
`kfl_dlss_api`, returning the C table in `runtime/nvn/vulkan/dlss_bridge.h`: only Vulkan handles and plain values
cross it. The runtime (`runtime/nvn/vulkan/dlss.c`) loads `kfl_dlss.dll` from the executable's folder when DLSS is
asked for; without it the game runs as before.

## Building it

Needs the Visual Studio C++ build tools and these files of the NGX SDK (github.com/NVIDIA/DLSS, tested with
v310.9.16), in one folder with the SDK's layout:

- `include/`: `nvsdk_ngx.h`, `nvsdk_ngx_defs.h`, `nvsdk_ngx_params.h`, `nvsdk_ngx_helpers.h`, `nvsdk_ngx_vk.h`,
  `nvsdk_ngx_defs_vk.h`, `nvsdk_ngx_helpers_vk.h`
- `lib/Windows_x86_64/x64/nvsdk_ngx_s.lib`
- `lib/Windows_x86_64/rel/nvngx_dlss.dll`

```bat
tools\dlss_bridge\build.cmd <SDK folder> <folder holding vulkan\vulkan.h>
```

Pass the two folders explicitly, or set `DLSS_SDK` to the NGX SDK folder and `VULKAN_SDK` to a Vulkan SDK installation.
The second argument is the folder containing `vulkan\vulkan.h` (for example MSYS2's `ucrt64\include`). The result is
`build\dlss\kfl_dlss.dll` with `nvngx_dlss.dll` copied beside it: put both next to `ForgottenLandRecomp.exe`.

## Trying it

`LARECOMP_DLSS=1` loads the bridge, enables the Vulkan extensions NGX lists and starts NGX after the device. The log
says whether DLSS can run and the render size of each mode, for example on an RTX 3080 (driver 621.40):

```
[dlss] DLSS Super Resolution available
[dlss] render sizes for 2560x1440: DLAA 2560x1440 Quality 1707x960 Balanced 1485x835 Performance 1280x720 Ultra Performance 853x480
```

NGX writes its own logs to `cache\ngx` in the data folder.

## How stage 3 works

- **Which objects move**: vertex uniform slot 0 of a G-buffer draw starts with the object's world matrix (three rows);
  the rows after it are camera-dependent. In the dump, with the camera moving, the world rows stayed the same in 97% of
  the draws (the scenery) and changed in about 30 of 1090 (Kirby, enemies, dust). A draw is matched with last frame's
  by its programs, mode, count, instances and its occurrence of that key; it is captured when its world matrix changed,
  and the frame after (the game moves its world every other frame at 60). Still scenery is not captured at all.
- **Capture**: those draws are drawn with the transform-feedback variant of their vertex shader (the ray-traced
  shadows' casters use the same), their clip positions after the game's vertex shader (skinning included) go into one
  of three buffers by frame.
- **Object motion** (`dlss_mv.c`, object pass): at the tonemap every pair of the same draw in this frame and the last
  is drawn again, with the scene depth tested, writing previous minus current position per pixel.
- **Merge** (window step): an object's motion where it is within a tenth of the image's height of the camera's (two
  copies of a mesh paired the wrong way round move far: the camera's then), the camera's elsewhere.
- **HUD**: rendered without the scene's jitter. Pixels changed after the tonemap get zero motion and a current-color
  bias in DLSS even when the frame has only camera motion. Camera cuts and gaps in valid scene frames reset history.

In the test scene, running Kirby's outline and the dust clouds no longer smear or step, and the health bar's edges are
close to the native image.

## Licence

The NGX SDK is NVIDIA's, under its own licence (`LICENSE.txt` in the SDK), not this repository's MIT licence. Neither
the SDK nor `nvngx_dlss.dll` is in the repository or the release zip. Before either ships, its terms need checking: it
restricts distributing the SDK in a way that makes it free to redistribute (section 3e), and an application using DLSS
must show NVIDIA's attribution (section 7).
