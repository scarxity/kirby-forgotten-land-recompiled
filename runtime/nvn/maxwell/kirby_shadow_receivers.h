#pragma once

#include <stdint.h>
#include <stdbool.h>

// Kirby 1.0.0's additive forward material pass samples its albedo/normal maps,
// diffuse illumination and reflected cube probes. Its final shaded color is
// reflected light, not emissive radiance. Do not feed it back as a local lamp.
static inline bool kirby_rt_reflective_material(uint64_t vertex, uint64_t fragment) {
    return vertex == UINT64_C(0xd4b383cc5015de93) && fragment == UINT64_C(0xcc947aee07bf46ba);
}

enum { KIRBY_SOFT_SHADOW_SET = 3 };
enum { KIRBY_RT_SOFT_SHADOW = 1, KIRBY_RT_INDIRECT = 2, KIRBY_RT_REFLECTIONS = 4, KIRBY_RT_HARD_SHADOW = 8,
       KIRBY_RT_LOCAL_LIGHTS = 16, KIRBY_RT_LOCAL_ONLY = 32 };
enum { KIRBY_RT_SHADOWS = KIRBY_RT_HARD_SHADOW | KIRBY_RT_SOFT_SHADOW,
       KIRBY_RT_STRENGTH_ROW = 66, KIRBY_RT_LIMITS_ROW = 67 };
enum { KIRBY_RT_DEFERRED_RECEIVER = 1 };
enum { KIRBY_RT_EMITTER_BUFFER = 22, KIRBY_RT_EMITTER_PARAMS = 23, KIRBY_RT_EMITTERS = 128,
       KIRBY_RT_EMITTER_SHARDS = 4, KIRBY_RT_EMITTER_MOMENTS = 10 };

typedef struct {
    uint64_t draw_hash, shader_hash;
    uint16_t uv_pc, depth_pc, visibility_pc;
    uint8_t sampler, uv_x, uv_y, depth, visibility;
} KirbyShadowReceiver;

// Kirby 1.0.0: the deferred and two forward exponential-shadow comparisons. PCs are byte
// offsets in the Maxwell instruction stream. Validate the full code-and-constants hash before
// using these offsets. UV is saved before the texture fetch reuses a component's register.
static const KirbyShadowReceiver kirby_shadow_receivers[] = {
    {0},
    {UINT64_C(0x3bf5e594186ba28b), UINT64_C(0xeb12f3863a05ac7f), 2128, 2264, 2352, 8, 3, 44, 43, 1},
    {UINT64_C(0x0df9b388bf0ee7a2), UINT64_C(0x66a21dc611dd2657), 1744, 1904, 1976, 3, 15, 21, 20, 14},
    {UINT64_C(0xbc66694d76551e7e), UINT64_C(0x29ae5a1054806eb7), 2000, 2128, 2192, 4, 21, 22, 20, 15},
};

enum { KIRBY_SHADOW_RECEIVER_COUNT = sizeof kirby_shadow_receivers / sizeof kirby_shadow_receivers[0] };
