// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace BbNeoArcadeHud {
struct PostProcessParams {
    unsigned int enabled = 0;
    float grading_intensity = 0.0f;
    float neon_boost = 0.0f;
    float nitro_intensity = 0.0f;
    float fuel_alert = 0.0f;
    float time_sec = 0.0f;
};

bool NeedsRender();
void Draw(bool menu_open);
void DrawMenuSection();
void FillPostProcess(PostProcessParams& out);
} // namespace BbNeoArcadeHud
