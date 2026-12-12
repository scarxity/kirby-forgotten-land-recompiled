#pragma once

// Appended after the caller's GLSL version and GL_EXT_ray_query declaration.
// Positions are in Vulkan light clip coordinates after division by W. The directional emitter
// has a disk of directions around +Z, in light-NDC XY units per depth unit.
// Trace the identical finite segment backwards from the receiver: nearby blockers
// can terminate traversal sooner. Reverse triangle culling too, preserving the
// exact original set of caster faces. The TLAS contains opaque triangles only.
static const char vk_rt_soft_shadow_glsl[] =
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
    "    vec3 direction = vec3(slope, 1.0);\n"
    "    vec3 end_point = vec3(origin, 0.0) + direction * t_max;\n"
    "    rayQueryInitializeEXT(query, scene, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullFrontFacingTrianglesEXT |\n"
    "                          gl_RayFlagsTerminateOnFirstHitEXT, 0xffu,\n"
    "                          end_point, 0.0, -direction, t_max - t_min);\n"
    "    rayQueryProceedEXT(query);\n"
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
