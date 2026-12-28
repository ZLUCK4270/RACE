//  SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
//  SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Frame;
}

namespace Vulkan::HostPasses {

class PostProcessingPass {
public:
    struct Settings {
        float gamma = 1.0f;
        u32 hdr = 0;
        u32 srgb_input = 0;
        // bbport: HDR output (PQ): the brightest the display shows in nits (0: the game's
        // picture as it is) and a brightness factor
        float hdr_peak = 0.0f;
        float hdr_gain = 1.0f;
        // Neo-Arcade Cyber-Street post-processing (0: bit-exact original path)
        u32 neo_enabled = 0;
        float neo_grading = 0.0f;
        float neo_neon = 0.0f;
        float neo_nitro = 0.0f;
        float neo_fuel_alert = 0.0f;
        float neo_time = 0.0f;
        float neo_pad = 0.0f;
    };
    static_assert(sizeof(Settings) == 48, "PostProcessingPass::Settings must match GLSL push constant layout");

    void Create(vk::Device device, vk::Format surface_format);

    void Render(vk::CommandBuffer cmdbuf, vk::ImageView input, vk::Extent2D input_size,
                Frame& output, Settings settings);

private:
    vk::UniquePipeline pipeline{};
    vk::UniquePipelineLayout pipeline_layout{};
    vk::UniqueDescriptorSetLayout desc_set_layout{};
    vk::UniqueSampler sampler{};
};

} // namespace Vulkan::HostPasses
