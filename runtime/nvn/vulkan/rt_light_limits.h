#pragma once

// Added RT light only. The game's own exposure, emissive sprites and tone mapper
// retain their original calibration. No frame history or automatic exposure.
// xy = contributing lights / local shadow samples; z = soft HDR peak (0: off).
static const char vk_rt_light_limits_glsl[] =
    "#ifndef KIRBY_RT_LIGHT_LIMITS\n"
    "#define KIRBY_RT_LIGHT_LIMITS vec4(128.0, 5.0, 0.0, 0.0)\n"
    "#endif\n"
    "vec3 kirby_rt_limit_radiance(vec3 value, float ceiling) {\n"
    "    if (any(isnan(value)) || any(isinf(value))) return vec3(0.0);\n"
    "    value = max(value, vec3(0.0));\n"
    "    float peak = max(value.r, max(value.g, value.b));\n"
    "    if (!(ceiling > 0.0) || peak <= ceiling * 0.5) return value;\n"
    "    float knee = ceiling * 0.5;\n"
    "    float limited = ceiling - knee * (knee / peak);\n"
    "    return value * (limited / peak);\n"
    "}\n";
