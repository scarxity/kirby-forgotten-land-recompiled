// Camera motion vectors for DLSS (exec.c dlss_*): a compute pass from the scene's depth and one matrix that takes this
// frame's NDC to the previous frame's clip space (the camera's movement; objects moving of their own are not in it).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "vk.h"

enum { VK_DLSS_MV_SETS = 4 };

typedef struct {
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorPool pool;
    VkDescriptorSet sets[VK_DLSS_MV_SETS];  // (one per frame in flight, by frame number)
} VkDlssMvPass;

typedef struct {
    float m[16];          // rows: this frame's (game) NDC -> the previous frame's clip space
    float origin[2];      // the scene viewport's origin in the target, pixels
    float size[2];        // and its size: the motion vectors cover it
    float jitter[2];      // this frame's viewport jitter, pixels (the surfaces were drawn this far off)
    float flip_y;         // the scene was drawn with the y flip (lower-left window origin)
    float pad;
} VkDlssMvParams;

// Objects' own motion: the G-buffer draws' triangles as captured this frame (transform feedback: the clip position after
// the game's vertex shader, divided - skinning and all) drawn again with the same draw's captured corners of the frame
// before as a second vertex stream; each pixel the scene depth keeps gets previous - current, in pixels. Into an RG16F
// colour target cleared to VK_DLSS_NO_MOTION where no object of both frames was.
#define VK_DLSS_NO_MOTION 65504.0f
typedef struct {
    VkPipelineLayout layout;
    VkPipeline pipeline;
} VkDlssObjectPass;
typedef struct { uint32_t cur_first, prev_first, count; } VkDlssObjectPair;  // vertices of the two captures
VkResult vk_dlss_object_create(VkDevice device, VkFormat depth_format, VkDlssObjectPass *pass, char *diagnostics,
                               size_t diagnostics_size);
// target: the object motion image (cleared here); depth: the scene depth (depth + stencil view, GENERAL, only tested).
// viewport: the G-buffer's, jitter included (the captured positions are the unjittered clip positions).
void vk_dlss_object_record(VkCommandBuffer command, const VkDlssObjectPass *pass, VkImageView target, VkImageView depth,
                           VkRect2D area, VkViewport viewport, VkBuffer cur, VkBuffer prev, const VkDlssObjectPair *pairs,
                           uint32_t npairs);

// Map the scene viewport's depth and motion to the actual color input for DLSS. Use object motion
// where it agrees with the camera's and mark the unjittered HUD in the current-color bias mask.
typedef struct {
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorPool pool;
    VkDescriptorSet sets[VK_DLSS_MV_SETS];
} VkDlssMergePass;
typedef struct {
    uint32_t size[2];
    float source_origin[2], source_size[2];  // viewport in the scene depth and motion textures
    float max_difference;                   // in source pixels
    uint32_t object, hud;
    uint32_t light_flags; // bit 0 current, bit 1 previous; only guides reconstruction confidence.
} VkDlssMergeParams;
VkResult vk_dlss_merge_create(VkDevice device, VkDlssMergePass *pass, char *diagnostics, size_t diagnostics_size);
void vk_dlss_merge_record(VkDevice device, VkCommandBuffer command, const VkDlssMergePass *pass, unsigned set_index,
                          VkSampler sampler, VkImageView camera, VkImageView object, VkImageView scene_depth,
                          VkImageView final_color, VkImageView before_hud, VkImageView motion, VkImageView bias,
                          VkImageView depth, VkImageView light_current, VkImageView light_previous,
                          const VkDlssMergeParams *params);

VkResult vk_dlss_mv_create(VkDevice device, VkDlssMvPass *pass, char *diagnostics, size_t diagnostics_size);
// depth: the scene depth (depth aspect view, GENERAL); mv: RG16F storage image (GENERAL), at least origin + size.
// Writes motion vectors in pixels, current to previous position (DLSS's convention). Record outside rendering.
void vk_dlss_mv_record(VkDevice device, VkCommandBuffer command, const VkDlssMvPass *pass, unsigned set_index,
                       VkImageView depth, VkSampler sampler, VkImageView mv, const VkDlssMvParams *params);
