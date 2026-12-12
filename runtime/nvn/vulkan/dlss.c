// NVIDIA DLSS through kfl_dlss.dll (dlss.h, dlss_bridge.h)
#include "dlss.h"
#include "../../rt.h"
#include "../../settings.h"
#include "../output_scale.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include "dlss_bridge.h"

static const KflDlssApi *api;
static bool tried;
static wchar_t exe_dir[MAX_PATH];

// The active upscaler follows the live setting. Test overrides keep their original
// semantics: LARECOMP_DLSS=1 uses the Resolution setting for its input size.
// The override is fixed at startup; only the actual menu choice stays live.
// Avoid repeated environment scans in every draw's DLSS hooks.
static int env_choice = -2;
static int dlss_env_choice(void) {
    if (env_choice == -2) {
        const char *e = getenv("LARECOMP_DLSS");
        env_choice = e && *e ? strcmp(e, "0") != 0 : -1;
    }
    return env_choice;
}
static bool from_env(void) { return dlss_env_choice() >= 0; }
bool vk_dlss_wanted(void) {
    int choice = dlss_env_choice();
    return choice >= 0 ? choice : g_settings.upscaler == UPSCALE_DLSS;
}

// kfl_dlss.dll from the executable's folder (with NVIDIA's nvngx_dlss.dll beside it), once
static const KflDlssApi *load(void) {
    if (tried) return api;
    tried = true;
    DWORD n = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return NULL;
    wchar_t *slash = wcsrchr(exe_dir, L'\\');
    if (slash) *slash = 0;
    wchar_t path[MAX_PATH + 16];
    _snwprintf(path, sizeof path / sizeof path[0], L"%ls\\kfl_dlss.dll", exe_dir);
    HMODULE mod = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) {
        LOG("[dlss] kfl_dlss.dll not found next to the executable (tools/dlss_bridge/build.cmd); DLSS off\n");
        return NULL;
    }
    PFN_kfl_dlss_api get = (PFN_kfl_dlss_api)(void *)GetProcAddress(mod, KFL_DLSS_EXPORT);
    const KflDlssApi *a = get ? get() : NULL;
    if (!a || a->abi != KFL_DLSS_ABI) {
        LOG("[dlss] kfl_dlss.dll is from another version (abi %u, want %u); DLSS off\n", a ? a->abi : 0, KFL_DLSS_ABI);
        FreeLibrary(mod);
        return NULL;
    }
    api = a;
    return api;
}

bool vk_dlss_prepare(void) {
    if (dlss_env_choice() == 0) return false;
    if (g_vk.phys && g_vk.props.vendorID != 0x10de) return false;
    return load()!=NULL;
}

void vk_dlss_settings_changed(void) {
    g_dlss_render_scale=0;
    if (g_vk.dlss && vk_dlss_wanted() && !from_env()) {
        int mode=g_settings.dlss_mode;
        if (mode<0 || mode>=N_DLSS_MODES) mode=DLSS_MODE_QUALITY;
        g_dlss_render_scale=g_dlss_mode_scale[mode];
    }
}

uint32_t vk_dlss_add_extensions(bool device, const char **ext, uint32_t n, uint32_t cap, const VkExtensionProperties *have,
                                uint32_t nhave) {
    if (!vk_dlss_prepare()) return n;
    uint32_t ni = 0, nd = 0;
    const char *const *ie = NULL, *const *de = NULL;
    if (!api->required_extensions(&ni, &ie, &nd, &de)) {
        LOG("[dlss] NGX did not list its Vulkan extensions\n");
        return n;
    }
    uint32_t count = device ? nd : ni;
    const char *const *want = device ? de : ie;
    for (uint32_t i = 0; i < count; i++) {
        // The backend uses Vulkan 1.2's buffer-device-address feature (also for RT).
        // NGX's legacy EXT request is incompatible with that core feature.
        if (device && !strcmp(want[i], VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME)) continue;
        bool listed = false, present = false;
        for (uint32_t j = 0; j < n; j++) listed |= !strcmp(ext[j], want[i]);
        for (uint32_t j = 0; j < nhave; j++) present |= !strcmp(have[j].extensionName, want[i]);
        if (listed) continue;
        if (!present) LOG("[dlss] the driver lacks %s extension %s\n", device ? "device" : "instance", want[i]);
        else if (n < cap) ext[n++] = want[i];
        else LOG("[dlss] no room for %s extension %s\n", device ? "device" : "instance", want[i]);
    }
    return n;
}

const struct KflDlssApi *vk_dlss_bridge(void) { return g_vk.dlss ? api : NULL; }

void vk_dlss_device_ready(void) {
    g_vk.dlss = false;
    if (!vk_dlss_prepare()) return;
    // NGX's logs and files: cache\ngx in the data folder (the working directory)
    CreateDirectoryW(L"cache", NULL);
    CreateDirectoryW(L"cache\\ngx", NULL);
    wchar_t data[MAX_PATH];
    if (!GetFullPathNameW(L"cache\\ngx", MAX_PATH, data, NULL)) wcscpy(data, L".");
    char msg[256] = "";
    g_vk.dlss = api->init(data, exe_dir, g_vk.inst, g_vk.phys, g_vk.dev, vkGetInstanceProcAddr, vkGetDeviceProcAddr, msg,
                          sizeof msg) != 0;
    LOG("[dlss] %s\n", msg);
    if (!g_vk.dlss) {
        if (g_settings.upscaler == UPSCALE_DLSS) LOG("[dlss] the Upscaler setting's DLSS can't run here: AMD FSR 1 instead\n");
        return;
    }
    vk_dlss_settings_changed();
    static const struct { int q; const char *name; } modes[] = {
        {KFL_DLSS_DLAA, "DLAA"}, {KFL_DLSS_QUALITY, "Quality"}, {KFL_DLSS_BALANCED, "Balanced"},
        {KFL_DLSS_PERFORMANCE, "Performance"}, {KFL_DLSS_ULTRA_PERFORMANCE, "Ultra Performance"},
    };
    static const uint32_t outs[][2] = {{1920, 1080}, {2560, 1440}, {3840, 2160}};
    for (unsigned o = 0; o < sizeof outs / sizeof outs[0]; o++) {
        char line[256];
        int at = snprintf(line, sizeof line, "[dlss] render sizes for %ux%u:", outs[o][0], outs[o][1]);
        for (unsigned m = 0; m < sizeof modes / sizeof modes[0] && at < (int)sizeof line; m++) {
            uint32_t w = 0, h = 0;
            if (api->optimal(outs[o][0], outs[o][1], modes[m].q, &w, &h))
                at += snprintf(line + at, sizeof line - at, " %s %ux%u", modes[m].name, w, h);
        }
        LOG("%s\n", line);
    }
}

#else  // (DLSS: Windows only for now)
bool vk_dlss_wanted(void) { return false; }
bool vk_dlss_prepare(void) { return false; }
void vk_dlss_settings_changed(void) { g_dlss_render_scale=0; }
uint32_t vk_dlss_add_extensions(bool device, const char **ext, uint32_t n, uint32_t cap, const VkExtensionProperties *have,
                                uint32_t nhave) {
    (void)device, (void)ext, (void)cap, (void)have, (void)nhave;
    return n;
}
void vk_dlss_device_ready(void) { g_vk.dlss = false; }
const struct KflDlssApi *vk_dlss_bridge(void) { return NULL; }
#endif
