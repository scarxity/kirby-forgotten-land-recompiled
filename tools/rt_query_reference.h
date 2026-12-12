// Frozen visibility and nearest-hit reference from the d10efa39 baseline.
#pragma once



// Appended after the caller's GLSL version and GL_EXT_ray_query declaration.
// Positions are in Vulkan light clip coordinates after division by W. The directional emitter
// has a disk of directions around +Z, in light-NDC XY units per depth unit. Trace from z = 0
// towards the receiver so the existing BLAS cull flags keep the same caster faces as rasterization.
static const char reference_vk_rt_soft_shadow_glsl[] =
    "const vec2 rt_soft_disk[12] = vec2[12](\n"
    "    vec2(0.40, 0.00), vec2(0.00, 0.40), vec2(-0.40, 0.00), vec2(0.00, -0.40),\n"
    "    vec2(0.80, 0.33), vec2(0.33, 0.80), vec2(-0.33, 0.80), vec2(-0.80, 0.33),\n"
    "    vec2(-0.80, -0.33), vec2(-0.33, -0.80), vec2(0.33, -0.80), vec2(0.80, -0.33));\n"
    "\n"
    "float rt_soft_sample(accelerationStructureEXT scene, vec3 receiver, vec2 slope, float bias) {\n"
    "    vec2 origin = receiver.xy - receiver.z * slope;\n"
    "    float t_min = 0.0;\n"
    "    for (int axis = 0; axis < 2; ++axis) {\n"
    "        if (abs(origin[axis]) > 1.0)\n"
    "            t_min = max(t_min, (sign(origin[axis]) - origin[axis]) / slope[axis]);\n"
    "    }\n"
    "    float t_max = receiver.z - bias;\n"
    "    if (t_max <= t_min) return 1.0;\n"
    "    rayQueryEXT query;\n"
    "    rayQueryInitializeEXT(query, scene, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullBackFacingTrianglesEXT |\n"
    "                          gl_RayFlagsTerminateOnFirstHitEXT, 0xffu,\n"
    "                          vec3(origin, 0.0), t_min, vec3(slope, 1.0), t_max);\n"
    "    while (rayQueryProceedEXT(query)) {}\n"
    "    return rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 1.0 : 0.0;\n"
    "}\n"
    "\n"
    "float rt_soft_visibility(accelerationStructureEXT scene, vec3 receiver, vec2 slope_radius, float bias,\n"
    "                         out float center_visibility) {\n"
    "    center_visibility = 1.0;\n"
    "    if (any(isnan(receiver)) || any(isinf(receiver)) || any(isnan(slope_radius)) ||\n"
    "        any(isinf(slope_radius)) || isnan(bias) || isinf(bias) ||\n"
    "        any(greaterThan(abs(receiver.xy), vec2(1.0))) || receiver.z <= 0.0 || receiver.z > 1.0) return 1.0;\n"
    "    bias = max(bias, 0.0);\n"
    "    slope_radius = clamp(slope_radius, vec2(0.0), vec2(0.5));\n"
    "    center_visibility = rt_soft_sample(scene, receiver, vec2(0.0), bias);\n"
    "    if (all(equal(slope_radius, vec2(0.0)))) return center_visibility;\n"
    "    float visibility = center_visibility;\n"
    "    for (int tap = 0; tap < rt_soft_disk.length(); ++tap)\n"
    "        visibility += rt_soft_sample(scene, receiver, rt_soft_disk[tap] * slope_radius, bias);\n"
    "    return visibility / float(1 + rt_soft_disk.length());\n"
    "}\n";



// The TLAS contains the opaque casters in light NDC. A direction transformed from world
// space carries its original length in the ray parameter, even with a nonuniform projection.
static const char reference_vk_rt_secondary_ray_glsl[] =
    "bool rt_finite(vec3 v) { return !any(isnan(v)) && !any(isinf(v)); }\n"
    "bool rt_inside_light(vec3 p) {\n"
    "    return all(lessThanEqual(abs(p.xy), vec2(1.0))) && p.z >= 0.0 && p.z <= 1.0;\n"
    "}\n"
    // The capture contains whole triangles. Leave secondary lighting rays bounded by their world-space radius.
    "float rt_secondary_distance(accelerationStructureEXT scene, vec3 origin, vec3 direction,\n"
    "                            float maximum, bool clip_to_light) {\n"
    "    if (!rt_finite(origin) || !rt_finite(direction) || !(maximum > 0.005) ||\n"
    "        isinf(maximum) || dot(direction, direction) < 1e-14) return -1.0;\n"
    "    if (clip_to_light) {\n"
    "        if (!rt_inside_light(origin)) return -1.0;\n"
    "        vec3 lo = vec3(-1.0, -1.0, 0.0), hi = vec3(1.0);\n"
    "        for (int i = 0; i < 3; ++i) {\n"
    "            if (direction[i] > 1e-7) maximum = min(maximum, (hi[i] - origin[i]) / direction[i]);\n"
    "            if (direction[i] < -1e-7) maximum = min(maximum, (lo[i] - origin[i]) / direction[i]);\n"
    "        }\n"
    "        if (maximum <= 0.005) return -1.0;\n"
    "    }\n"
    "    rayQueryEXT query;\n"
    "    rayQueryInitializeEXT(query, scene, gl_RayFlagsOpaqueEXT, 0xffu, origin, 0.005, direction, maximum);\n"
    "    while (rayQueryProceedEXT(query)) {}\n"
    "    return rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionTriangleEXT\n"
    "        ? rayQueryGetIntersectionTEXT(query, true) : -1.0;\n"
    "}\n";
