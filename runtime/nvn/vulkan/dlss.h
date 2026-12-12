// NVIDIA DLSS Super Resolution (Windows, NVIDIA RTX): optional bridge and NGX
// capability setup. exec.c supplies camera/object motion, reconstruction bias
// and the per-frame upscale. See docs/dlss.md and tools/dlss_bridge.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "vk.h"

bool vk_dlss_wanted(void);
// Device capabilities are prepared even when another upscaler is initially selected,
// so the player can switch to DLSS without restarting the game.
bool vk_dlss_prepare(void);
void vk_dlss_settings_changed(void);
// The extensions NGX needs that the driver has and ext[] lacks, appended (up to cap). device: device extensions, else
// instance ones. Returns the new count.
uint32_t vk_dlss_add_extensions(bool device, const char **ext, uint32_t n, uint32_t cap, const VkExtensionProperties *have,
                                uint32_t nhave);
// After the device and its allocator exist: NGX starts; g_vk.dlss tells whether DLSS can run.
void vk_dlss_device_ready(void);
// The bridge's table (dlss_bridge.h) once g_vk.dlss, else NULL
struct KflDlssApi;
const struct KflDlssApi *vk_dlss_bridge(void);
