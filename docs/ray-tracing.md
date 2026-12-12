# Experimental Vulkan ray tracing

Ray tracing is optional and disabled by default. It requires Vulkan ray queries,
acceleration structures and the device features checked at startup. The launcher
and in-game Graphics menu expose hard shadows, soft shadows, indirect diffuse
lighting, reflections and emissive local lights, with separate strengths.

The renderer reuses geometry from the game's opaque shadow casters. It respects
their face culling, winding and depth bias; vegetation and other unsupported
casters retain raster shadows. Indirect lighting and reflections shade validated
visible hits using current-frame material buffers and use environment probes
where surface data is unavailable. This is a hybrid renderer, not full-scene path
tracing; geometry absent from the captured caster set cannot occlude a ray.

## Dynamic lights

Accepted emissive effect draws accumulate world-space positions and color on the
GPU. Their light is resolved and applied before that frame's HDR post-processing,
with finite-distance shadow queries, distance falloff, surface orientation and
material response. The game's tone mapper handles the result. A light's source
strength does not depend on its screen coverage.

Nearby sources with substantially different hues are not treated as duplicate
particle layers. Compatible layers average their hue rather than replacing it
with the strongest sprite's color. One verified additive material pass that
shades reflected light is excluded from emitter capture; the original draw is
unchanged.

`rt_fire_stability` compensates recurring rapid changes in stationary particle
layers. Warm particle programs observed in the fire test also qualify when their
per-layer energy varies. The correction redistributes current-frame power: it
does not retain an absent source, delay a new source, or smooth its position.
Moving effects, new families, scene gaps and ordinary single-light pulses bypass
this history. This targeted heuristic still needs broader scene validation.

Dynamic light luminance is also written to a separate attachment. DLSS compares
current and reprojected previous light to bias reconstruction where illumination
changes, including onset and disappearance. The mask does not lower HDR light
intensity. [DLSS setup and limitations](dlss.md) describe the optional bridge.

## Controls and cost

- `rt_light_budget`: 4, 8, 16, or all contributing local lights. The selection uses
  estimated surface contribution rather than particle draw order.
- `rt_light_shadow_quality`: low, medium, or high (1, 3, or 5 real shadow queries
  per local light).
- `rt_light_peak`: natural, balanced, bright, or off. This is a soft HDR ceiling
  for added local radiance, not exposure control for the original scene.
- `rt_fire_stability`: enable the selective particle correction.
- Shadow, soft-shadow, indirect, reflection and local-light strengths remain
  independent. Turning down one does not change the others' strength values.

Cost varies with geometry, resolution, ray effects and light count. No all-scene
60 FPS guarantee is made, including with DLSS Quality.

## Validation scope

`make test-ray-query` builds game-free GPU tests for light onset/extinction,
occlusion, finite segments, material response, independent strengths, caster
culling/depth bias, reordered colored emitters, local-light budgets and particle
power conservation. The tests also exercise DLSS viewport/depth/motion/HUD inputs.
CPU-only synchronization, index-growth and display-setting tests run in CI.

The particle tests measure synthetic source energy. They do not prove that floor
or wall illumination is flicker-free in every gameplay scene. Fire-Kirby's most
recent color/particle correction has not yet been visually confirmed by the
player. Further scene testing is required; the effects remain experimental.
