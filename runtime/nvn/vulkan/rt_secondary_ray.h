#pragma once

// The TLAS contains the opaque casters in light NDC. A direction transformed from world
// space carries its original length in the ray parameter, even with a nonuniform projection.
static const char vk_rt_secondary_ray_glsl[] =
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
    // Opaque triangle candidates are committed internally; there are no AABBs
    // in this TLAS. One Proceed completes the full nearest-hit traversal.
    "    rayQueryProceedEXT(query);\n"
    "    return rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionTriangleEXT\n"
    "        ? rayQueryGetIntersectionTEXT(query, true) : -1.0;\n"
    "}\n";
