#ifndef NVN_VULKAN_RT_SHADOW_SHADER_H
#define NVN_VULKAN_RT_SHADOW_SHADER_H

// Bind a TLAS of opaque triangle casters, a uint visibility buffer, and a VkRtShadowRay buffer
// at set 0 bindings 0, 1, and 2, respectively. Push one uint32_t ray count before dispatch.
// The visibility convention is 0 for an occluded ray and 1 for an unobstructed ray.
// Match the 64 rays per workgroup and VkRtShadowRay layout in rt_shadow.h.
static const char vk_rt_shadow_compute_glsl[] =
    "#version 460\n"
    "#extension GL_EXT_ray_query : require\n"
    "layout(local_size_x = 64) in;\n"
    "layout(set = 0, binding = 0) uniform accelerationStructureEXT casters;\n"
    "layout(set = 0, binding = 1, std430) writeonly buffer ShadowResults { uint visibility[]; };\n"
    "struct ShadowRay { vec4 origin_tmin; vec4 direction_tmax; };\n"
    "layout(set = 0, binding = 2, std430) readonly buffer ShadowRays { ShadowRay rays[]; };\n"
    "layout(push_constant, std430) uniform ShadowDispatch { uint ray_count; };\n"
    "\n"
    "uint trace_visibility(ShadowRay ray) {\n"
    "    vec4 origin_tmin = ray.origin_tmin;\n"
    "    vec4 direction_tmax = ray.direction_tmax;\n"
    "    if (any(isnan(origin_tmin)) || any(isinf(origin_tmin)) ||\n"
    "        any(isnan(direction_tmax)) || any(isinf(direction_tmax)) ||\n"
    "        origin_tmin.w < 0.0 || direction_tmax.w <= origin_tmin.w ||\n"
    "        all(equal(direction_tmax.xyz, vec3(0.0)))) return 1u;\n"
    "\n"
    "    rayQueryEXT query;\n"
    "    rayQueryInitializeEXT(query, casters, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT,\n"
    "                          0xffu, origin_tmin.xyz, origin_tmin.w, direction_tmax.xyz, direction_tmax.w);\n"
    "    while (rayQueryProceedEXT(query)) {}\n"
    "    return rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 1u : 0u;\n"
    "}\n"
    "\n"
    "void main() {\n"
    "    uint index = gl_GlobalInvocationID.x;\n"
    "    if (index >= ray_count || index >= uint(rays.length()) || index >= uint(visibility.length())) return;\n"
    "    visibility[index] = trace_visibility(rays[index]);\n"
    "}\n";

#endif
