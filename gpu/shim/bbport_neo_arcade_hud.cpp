// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_neo_arcade_hud.h"

#include "../../src/runtime_neo_arcade.h"
#include "imgui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <sys/stat.h>

namespace {

std::atomic<bool> g_preview_enabled{false};
std::atomic<bool> g_grading_enabled{false};
std::atomic<float> g_grading_intensity{0.65f};
std::atomic<float> g_neon_boost{0.55f};
std::atomic<bool> g_reactive_pulse{true};
std::atomic<bool> g_pp_user_override{false};

std::mutex g_cfg_mutex;
bool g_pp_cfg_loaded = false;
std::time_t g_pp_cfg_checked = 0;
std::time_t g_pp_cfg_mtime = 0;
long long g_pp_cfg_size = -1;

const auto g_start_time = std::chrono::steady_clock::now();

constexpr ImU32 kColBg        = IM_COL32(10, 12, 22, 199);   // rgba(10, 12, 22, 0.78)
constexpr ImU32 kColBgDeep    = IM_COL32(6, 8, 16, 220);
constexpr ImU32 kColEmptyCell = IM_COL32(36, 40, 56, 200);
constexpr ImU32 kColTextDim   = IM_COL32(150, 175, 200, 220);
constexpr ImU32 kColTextMain  = IM_COL32(236, 246, 255, 255);

inline ImU32 ColCyan(int alpha = 255)    { return IM_COL32(0, 240, 255, alpha); }
inline ImU32 ColMagenta(int alpha = 255) { return IM_COL32(255, 42, 109, alpha); }
inline ImU32 ColAmber(int alpha = 255)   { return IM_COL32(255, 176, 0, alpha); }
inline ImU32 ColRed(int alpha = 255)     { return IM_COL32(255, 46, 76, alpha); }

float ElapsedSeconds() {
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<float>(now - g_start_time).count();
}

char* TrimWhitespace(char* s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    std::size_t len = std::strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

void LoadPostProcessConfig() {
    bool enabled = false;
    float intensity = 0.65f;
    float neon = 0.55f;
    bool reactive = true;
    bool saw_grading_key = false;

    const char* path = std::getenv("BB_CONFIG");
    FILE* f = (path && *path) ? std::fopen(path, "r") : nullptr;
    if (f) {
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            char* p = TrimWhitespace(line);
            if (!*p || *p == '#' || *p == ';') continue;
            char* eq = std::strchr(p, '=');
            if (!eq) continue;
            *eq = '\0';
            char* key = TrimWhitespace(p);
            char* val = TrimWhitespace(eq + 1);
            if (std::strcmp(key, "neo_arcade_grading") == 0) {
                saw_grading_key = true;
                enabled = std::atoi(val) != 0;
            } else if (std::strcmp(key, "neo_arcade_grading_intensity") == 0) {
                intensity = std::clamp(static_cast<float>(std::atof(val)), 0.0f, 1.0f);
            } else if (std::strcmp(key, "neo_arcade_neon_boost") == 0) {
                neon = std::clamp(static_cast<float>(std::atof(val)), 0.0f, 1.0f);
            } else if (std::strcmp(key, "neo_arcade_reactive_pulse") == 0) {
                reactive = std::atoi(val) != 0;
            }
        }
        std::fclose(f);
    }

    if (!saw_grading_key) {
        const char* env_g = std::getenv("BB_NEO_ARCADE_GRADING");
        if (env_g && std::strcmp(env_g, "1") == 0) {
            enabled = true;
        }
    }

    if (!g_pp_user_override.load(std::memory_order_relaxed)) {
        g_grading_enabled.store(enabled, std::memory_order_relaxed);
        g_grading_intensity.store(intensity, std::memory_order_relaxed);
        g_neon_boost.store(neon, std::memory_order_relaxed);
        g_reactive_pulse.store(reactive, std::memory_order_relaxed);
    }
}

void RefreshPostProcessConfig() {
    if (g_pp_user_override.load(std::memory_order_relaxed)) {
        return;
    }
    const std::time_t now = std::time(nullptr);
    std::lock_guard<std::mutex> lock{g_cfg_mutex};
    if (g_pp_cfg_loaded && now == g_pp_cfg_checked) {
        return;
    }
    g_pp_cfg_checked = now;

    const char* path = std::getenv("BB_CONFIG");
    if (!path || !*path) {
        if (!g_pp_cfg_loaded) {
            LoadPostProcessConfig();
            g_pp_cfg_loaded = true;
        }
        return;
    }

    struct stat st{};
    if (stat(path, &st) != 0) {
        if (!g_pp_cfg_loaded) {
            LoadPostProcessConfig();
            g_pp_cfg_loaded = true;
        }
        return;
    }

    const long long size = static_cast<long long>(st.st_size);
    if (g_pp_cfg_loaded && st.st_mtime == g_pp_cfg_mtime && size == g_pp_cfg_size) {
        return;
    }
    g_pp_cfg_mtime = st.st_mtime;
    g_pp_cfg_size = size;
    LoadPostProcessConfig();
    g_pp_cfg_loaded = true;
}

void BuildSlantedQuad(ImVec2 pts[4], float x, float y, float w, float h, float skew) {
    pts[0] = ImVec2(x + skew, y);
    pts[1] = ImVec2(x + w + skew, y);
    pts[2] = ImVec2(x + w, y + h);
    pts[3] = ImVec2(x, y + h);
}

void AddSlantedQuad(ImDrawList* dl, float x, float y, float w, float h, float skew, ImU32 fill) {
    ImVec2 pts[4];
    BuildSlantedQuad(pts, x, y, w, h, skew);
    dl->AddConvexPolyFilled(pts, 4, fill);
}

void AddSlantedOutline(ImDrawList* dl, float x, float y, float w, float h, float skew,
                       ImU32 color, float thickness) {
    ImVec2 pts[4];
    BuildSlantedQuad(pts, x, y, w, h, skew);
    dl->AddPolyline(pts, 4, color, ImDrawFlags_Closed, thickness);
}

void AddSlantedGlow(ImDrawList* dl, float x, float y, float w, float h, float skew,
                    int r, int g, int b, float scale, float intensity) {
    const float pads[3] = {2.5f * scale, 5.5f * scale, 9.5f * scale};
    const float alphas[3] = {0.26f, 0.14f, 0.07f};
    for (int i = 0; i < 3; ++i) {
        const float p = pads[i];
        const int a = std::clamp(static_cast<int>(255.0f * alphas[i] * intensity), 0, 255);
        AddSlantedQuad(dl, x - p, y - p, w + p * 2.0f, h + p * 2.0f, skew, IM_COL32(r, g, b, a));
    }
}

void AddTextShadowed(ImDrawList* dl, ImFont* font, float size, const ImVec2& pos,
                     ImU32 color, const char* text, float scale) {
    const int alpha = static_cast<int>((color >> IM_COL32_A_SHIFT) & 0xFF);
    dl->AddText(font, size, ImVec2(pos.x + 1.5f * scale, pos.y + 1.5f * scale),
                IM_COL32(0, 0, 0, std::min(alpha, 180)), text);
    dl->AddText(font, size, pos, color, text);
}

NeoArcadeHudState BuildPreviewState(float elapsed) {
    NeoArcadeHudState st{};
    st.enabled = 1;
    st.race_active = 1;
    st.nitro_max_charges = 3;
    st.nitro_duration = 2.5f;

    const float t = std::fmod(elapsed, 16.0f);
    if (t < 4.0f) {
        const float u = t / 4.0f;
        st.lap = 2;
        st.fuel = 85.0f - 33.0f * u;
        st.nitro_charges = 3;
        st.speed = 2150.0f + 180.0f * std::sin(t * 2.2f);
        st.speed_scale = 1.0f;
        st.track_ratio = 0.25f + 0.20f * u;
    } else if (t < 7.5f) {
        const float u = (t - 4.0f) / 3.5f;
        st.lap = 2;
        st.fuel = 52.0f - 28.0f * u;
        st.nitro_active = u < 0.72f ? 1 : 0;
        st.nitro_remaining = st.nitro_active ? st.nitro_duration * (1.0f - u / 0.72f) : 0.0f;
        st.nitro_charges = 2;
        st.speed = st.nitro_active ? 2980.0f : 2320.0f;
        st.speed_scale = st.nitro_active ? 1.30f : 1.0f;
        st.track_ratio = 0.45f + 0.25f * u;
    } else if (t < 10.5f) {
        const float u = (t - 7.5f) / 3.0f;
        st.lap = 2;
        st.fuel = 24.0f - 18.0f * u;
        st.nitro_charges = 1;
        st.speed = 2050.0f - 160.0f * u;
        st.speed_scale = 1.0f;
        st.track_ratio = 0.70f + 0.20f * u;
    } else if (t < 12.0f) {
        st.lap = 2;
        st.fuel = 0.0f;
        st.fuel_empty = 1;
        st.nitro_charges = 0;
        st.speed = 920.0f;
        st.speed_scale = 0.45f;
        st.track_ratio = 0.90f + 0.06f * ((t - 10.5f) / 1.5f);
    } else {
        const float u = (t - 12.0f) / 4.0f;
        st.lap = 3;
        st.in_pit_zone = 1;
        st.fuel = 100.0f * u;
        st.nitro_charges = std::min(3, 1 + static_cast<int>(u * 3.0f));
        st.speed = 1480.0f + 420.0f * u;
        st.speed_scale = 1.0f;
        st.track_ratio = std::fmod(0.96f + 0.08f * u, 1.0f);
    }
    return st;
}

void DrawPitBanner(ImDrawList* dl, ImFont* font, const ImGuiViewport* vp,
                   float scale, float elapsed, float fuel_pct) {
    const float banner_w = 420.0f * scale;
    const float banner_h = 56.0f * scale;
    const float skew = 16.0f * scale;
    const float cx = vp->WorkPos.x + vp->WorkSize.x * 0.5f;
    const float bx = cx - banner_w * 0.5f - skew * 0.5f;
    const float by = vp->WorkPos.y + 34.0f * scale;

    const float pulse = 0.65f + 0.35f * std::sin(elapsed * 8.0f);
    AddSlantedGlow(dl, bx, by, banner_w, banner_h, skew, 0, 240, 255, scale, pulse);
    AddSlantedQuad(dl, bx, by, banner_w, banner_h, skew, kColBg);

    // Animated scan bar sweeping across the banner bottom.
    const float sweep = std::fmod(elapsed * 0.9f, 1.0f);
    const float seg_w = banner_w * 0.28f;
    const float seg_x = bx + (banner_w - seg_w) * sweep;
    AddSlantedQuad(dl, seg_x, by + banner_h - 4.0f * scale, seg_w, 4.0f * scale,
                   skew * 0.07f, ColCyan(static_cast<int>(210.0f * pulse)));

    AddSlantedOutline(dl, bx, by, banner_w, banner_h, skew, ColCyan(235), 2.0f * scale);

    char label[64];
    std::snprintf(label, sizeof label, "PIT STOP // REFUELING");
    const float title_sz = 20.0f * scale;
    const ImVec2 tsz = font->CalcTextSizeA(title_sz, FLT_MAX, 0.0f, label);
    AddTextShadowed(dl, font, title_sz,
                    ImVec2(cx - tsz.x * 0.5f, by + 9.0f * scale),
                    ColCyan(255), label, scale);

    char sub[32];
    std::snprintf(sub, sizeof sub, "FUEL %d%%", static_cast<int>(std::round(fuel_pct)));
    const float sub_sz = 14.0f * scale;
    const ImVec2 ssz = font->CalcTextSizeA(sub_sz, FLT_MAX, 0.0f, sub);
    AddTextShadowed(dl, font, sub_sz,
                    ImVec2(cx - ssz.x * 0.5f, by + 32.0f * scale),
                    kColTextMain, sub, scale);
}

} // namespace

namespace BbNeoArcadeHud {

bool NeedsRender() {
    if (g_preview_enabled.load(std::memory_order_relaxed)) {
        return true;
    }
    NeoArcadeHudState st{};
    runtime_neo_arcade_hud_state(&st);
    return st.enabled != 0 && st.race_active != 0;
}

void Draw(bool menu_open) {
    const bool preview = g_preview_enabled.load(std::memory_order_relaxed);
    if (!preview && menu_open) {
        return;
    }

    const float elapsed = ElapsedSeconds();
    NeoArcadeHudState st{};
    if (preview) {
        st = BuildPreviewState(elapsed);
    } else {
        runtime_neo_arcade_hud_state(&st);
        if (!st.enabled || !st.race_active) {
            return;
        }
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImFont* font = ImGui::GetFont();
    if (!vp || !font) {
        return;
    }

    ImDrawList* dl = menu_open ? ImGui::GetBackgroundDrawList() : ImGui::GetForegroundDrawList();
    if (!dl) {
        return;
    }

    const float s = std::clamp(vp->WorkSize.y / 1080.0f, 0.70f, 2.25f);
    const float skew = 14.0f * s;
    const float deck_h = 84.0f * s;
    const float gap = 12.0f * s;

    const float speed_w = 136.0f * s;
    const float main_w = 390.0f * s;
    const float total_w = speed_w + gap + main_w + skew;

    const float cx = vp->WorkPos.x + vp->WorkSize.x * 0.5f;
    const float start_x = cx - total_w * 0.5f;
    const float base_y = vp->WorkPos.y + vp->WorkSize.y - deck_h - 28.0f * s;

    const float fuel = std::clamp(st.fuel, 0.0f, 100.0f);
    const bool is_empty = st.fuel_empty != 0 || fuel <= 0.01f;
    const bool is_low = !is_empty && fuel < 20.0f;
    const bool is_warn = !is_empty && !is_low && fuel < 35.0f;
    const bool blink_on = std::sin(elapsed * 14.0f) >= 0.0f;

    // 1. Left slanted speed & lap module.
    AddSlantedQuad(dl, start_x, base_y, speed_w, deck_h, skew, kColBg);
    AddSlantedQuad(dl, start_x, base_y, 5.0f * s, deck_h, skew, ColCyan(235));
    AddSlantedOutline(dl, start_x, base_y, speed_w, deck_h, skew,
                      st.nitro_active ? ColMagenta(220) : ColCyan(190), 1.8f * s);

    const int kmh = std::max(0, static_cast<int>(std::round(st.speed * 0.1f)));
    char speed_buf[16];
    std::snprintf(speed_buf, sizeof speed_buf, "%d", kmh);
    const float speed_sz = 34.0f * s;
    AddTextShadowed(dl, font, speed_sz,
                    ImVec2(start_x + 22.0f * s, base_y + 11.0f * s),
                    st.nitro_active ? ColMagenta(255) : kColTextMain, speed_buf, s);
    AddTextShadowed(dl, font, 12.0f * s,
                    ImVec2(start_x + 20.0f * s, base_y + 49.0f * s),
                    kColTextDim, "KM/H", s);

    char lap_buf[20];
    std::snprintf(lap_buf, sizeof lap_buf, "LAP %d", std::max(1, st.lap));
    AddTextShadowed(dl, font, 13.0f * s,
                    ImVec2(start_x + 68.0f * s, base_y + 52.0f * s),
                    ColCyan(245), lap_buf, s);

    // 2. Main slanted telemetry chassis (Fuel + Nitro).
    const float main_x = start_x + speed_w + gap;
    if (st.nitro_active) {
        const float glow_pulse = 0.70f + 0.30f * std::sin(elapsed * 18.0f);
        AddSlantedGlow(dl, main_x, base_y, main_w, deck_h, skew, 255, 42, 109, s, glow_pulse);
    } else if (is_empty || (is_low && blink_on)) {
        AddSlantedGlow(dl, main_x, base_y, main_w, deck_h, skew, 255, 46, 76, s, 0.75f);
    }

    AddSlantedQuad(dl, main_x, base_y, main_w, deck_h, skew, kColBg);
    const ImU32 frame_col = st.nitro_active ? ColMagenta(245)
                          : (is_empty || (is_low && blink_on)) ? ColRed(245)
                          : ColCyan(220);
    AddSlantedOutline(dl, main_x, base_y, main_w, deck_h, skew, frame_col, 2.0f * s);

    // Corner top accent stripe.
    AddSlantedQuad(dl, main_x + 2.0f * s, base_y, main_w * 0.35f, 3.0f * s,
                   skew * 0.04f, frame_col);

    if (preview) {
        const char* ptag = "PREVIEW";
        const float p_sz = 11.0f * s;
        const ImVec2 psz = font->CalcTextSizeA(p_sz, FLT_MAX, 0.0f, ptag);
        const float px = main_x + main_w - psz.x + 2.0f * s;
        const float py = base_y - 16.0f * s;
        AddSlantedQuad(dl, px - 7.0f * s, py - 1.0f * s, psz.x + 14.0f * s, 14.0f * s,
                       4.0f * s, IM_COL32(255, 42, 109, 200));
        dl->AddText(font, p_sz, ImVec2(px, py), kColTextMain, ptag);
    }

    // FUEL section (upper row).
    const float inner_pad = 16.0f * s;
    const float fuel_bar_x = main_x + inner_pad + 6.0f * s;
    const float fuel_bar_y = base_y + 24.0f * s;
    const float fuel_bar_w = main_w - inner_pad * 2.0f;
    const float fuel_bar_h = 15.0f * s;
    const float fuel_skew = 6.0f * s;

    const ImU32 fuel_col = is_empty ? ColRed(255)
                         : is_low   ? ColRed(blink_on ? 255 : 140)
                         : is_warn  ? ColAmber(255)
                                    : ColCyan(255);

    AddTextShadowed(dl, font, 12.0f * s,
                    ImVec2(fuel_bar_x + 6.0f * s, base_y + 7.0f * s),
                    kColTextDim, "FUEL", s);

    if (is_empty) {
        AddTextShadowed(dl, font, 12.0f * s,
                        ImVec2(fuel_bar_x + 56.0f * s, base_y + 7.0f * s),
                        ColRed(255), "EMPTY", s);
    } else if (is_low && blink_on) {
        AddTextShadowed(dl, font, 12.0f * s,
                        ImVec2(fuel_bar_x + 56.0f * s, base_y + 7.0f * s),
                        ColRed(255), "LOW FUEL", s);
    }

    char fuel_pct[16];
    std::snprintf(fuel_pct, sizeof fuel_pct, "%d%%", static_cast<int>(std::round(fuel)));
    const float fpct_sz = 13.0f * s;
    const ImVec2 fsz = font->CalcTextSizeA(fpct_sz, FLT_MAX, 0.0f, fuel_pct);
    AddTextShadowed(dl, font, fpct_sz,
                    ImVec2(fuel_bar_x + fuel_bar_w - fsz.x + 2.0f * s, base_y + 6.0f * s),
                    fuel_col, fuel_pct, s);

    AddSlantedQuad(dl, fuel_bar_x, fuel_bar_y, fuel_bar_w, fuel_bar_h, fuel_skew, kColBgDeep);
    const float fill_w = fuel_bar_w * (fuel / 100.0f);
    if (fill_w > 1.0f) {
        if (is_low && blink_on) {
            AddSlantedGlow(dl, fuel_bar_x, fuel_bar_y, fill_w, fuel_bar_h, fuel_skew,
                           255, 46, 76, s, 0.55f);
        }
        AddSlantedQuad(dl, fuel_bar_x, fuel_bar_y, fill_w, fuel_bar_h, fuel_skew, fuel_col);
    }
    // 25% / 50% / 75% tick marks.
    for (int t = 1; t <= 3; ++t) {
        const float tx = fuel_bar_x + fuel_bar_w * (static_cast<float>(t) * 0.25f);
        dl->AddLine(ImVec2(tx + fuel_skew, fuel_bar_y),
                    ImVec2(tx, fuel_bar_y + fuel_bar_h),
                    IM_COL32(10, 12, 22, 180), 1.5f * s);
    }
    AddSlantedOutline(dl, fuel_bar_x, fuel_bar_y, fuel_bar_w, fuel_bar_h, fuel_skew,
                      IM_COL32(0, 240, 255, 110), 1.2f * s);

    // 3. NITRO section (lower row).
    const float nitro_label_y = base_y + 44.0f * s;
    const float nitro_y = base_y + 60.0f * s;
    const float nitro_x = main_x + inner_pad;
    const float nitro_h = 14.0f * s;
    const int max_charges = std::clamp(st.nitro_max_charges, 1, 10);
    const int charges = std::clamp(st.nitro_charges, 0, max_charges);

    AddTextShadowed(dl, font, 12.0f * s,
                    ImVec2(nitro_x + 6.0f * s, nitro_label_y),
                    st.nitro_active ? ColMagenta(255) : kColTextDim,
                    st.nitro_active ? "NITRO // ACTIVE" : "NITRO", s);

    char nbuf[16];
    std::snprintf(nbuf, sizeof nbuf, "%d / %d", charges, max_charges);
    const ImVec2 nsz = font->CalcTextSizeA(12.0f * s, FLT_MAX, 0.0f, nbuf);
    AddTextShadowed(dl, font, 12.0f * s,
                    ImVec2(nitro_x + fuel_bar_w - nsz.x + 2.0f * s, nitro_label_y),
                    st.nitro_active ? ColMagenta(255) : ColCyan(235), nbuf, s);

    if (st.nitro_active && st.nitro_duration > 0.01f) {
        const float ratio = std::clamp(st.nitro_remaining / st.nitro_duration, 0.0f, 1.0f);
        const float drain_w = fuel_bar_w * ratio;
        AddSlantedQuad(dl, nitro_x, nitro_y, fuel_bar_w, nitro_h, fuel_skew, kColBgDeep);
        if (drain_w > 1.0f) {
            AddSlantedGlow(dl, nitro_x, nitro_y, drain_w, nitro_h, fuel_skew,
                           255, 42, 109, s, 0.90f);
            AddSlantedQuad(dl, nitro_x, nitro_y, drain_w, nitro_h, fuel_skew, ColMagenta(255));
        }
        AddSlantedOutline(dl, nitro_x, nitro_y, fuel_bar_w, nitro_h, fuel_skew,
                          ColMagenta(235), 1.4f * s);
    } else {
        const float cell_gap = 6.0f * s;
        const float cell_w = (fuel_bar_w - cell_gap * static_cast<float>(max_charges - 1)) /
                             static_cast<float>(max_charges);
        for (int i = 0; i < max_charges; ++i) {
            const float cx_cell = nitro_x + static_cast<float>(i) * (cell_w + cell_gap);
            const bool lit = i < charges;
            if (lit) {
                AddSlantedGlow(dl, cx_cell, nitro_y, cell_w, nitro_h, fuel_skew,
                               0, 240, 255, s, 0.45f);
                AddSlantedQuad(dl, cx_cell, nitro_y, cell_w, nitro_h, fuel_skew, ColCyan(240));
                AddSlantedOutline(dl, cx_cell, nitro_y, cell_w, nitro_h, fuel_skew,
                                  IM_COL32(200, 255, 255, 220), 1.1f * s);
            } else {
                AddSlantedQuad(dl, cx_cell, nitro_y, cell_w, nitro_h, fuel_skew, kColEmptyCell);
                AddSlantedOutline(dl, cx_cell, nitro_y, cell_w, nitro_h, fuel_skew,
                                  IM_COL32(80, 92, 120, 140), 1.0f * s);
            }
        }
    }

    // 4. Dynamic Pit Stop banner (top-center, only when refueling in pit zone).
    if (st.in_pit_zone) {
        DrawPitBanner(dl, font, vp, s, elapsed, fuel);
    }
}

void DrawMenuSection() {
    if (!ImGui::CollapsingHeader("Neo-Arcade")) {
        return;
    }

    bool preview = g_preview_enabled.load(std::memory_order_relaxed);
    if (ImGui::Checkbox("Preview HUD", &preview)) {
        g_preview_enabled.store(preview, std::memory_order_relaxed);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(simulated telemetry visible behind menu)");

    NeoArcadeHudState live{};
    runtime_neo_arcade_hud_state(&live);

    const ImVec4 cyan(0.0f, 0.94f, 1.0f, 1.0f);
    const ImVec4 magenta(1.0f, 0.16f, 0.43f, 1.0f);
    const ImVec4 amber(1.0f, 0.69f, 0.0f, 1.0f);
    const ImVec4 red(1.0f, 0.18f, 0.30f, 1.0f);
    const ImVec4 dim(0.65f, 0.70f, 0.78f, 1.0f);

    ImGui::Text("neo_arcade_mode:");
    ImGui::SameLine();
    ImGui::TextColored(live.enabled ? cyan : dim, "%s", live.enabled ? "ON (bbport.ini)" : "OFF");

    ImGui::Text("Race state:");
    ImGui::SameLine();
    ImGui::TextColored(live.race_active ? cyan : dim, "%s", live.race_active ? "ACTIVE" : "IDLE");

    const ImVec4 fuel_col = live.fuel_empty ? red
                          : live.fuel < 20.0f ? red
                          : live.fuel < 35.0f ? amber
                          : cyan;
    ImGui::Text("Fuel:");
    ImGui::SameLine();
    ImGui::TextColored(live.enabled ? fuel_col : dim, "%.1f%% %s",
                       live.fuel, live.fuel_empty ? "[EMPTY]" : (live.fuel < 20.0f ? "[LOW]" : ""));

    ImGui::Text("Nitro:");
    ImGui::SameLine();
    if (live.nitro_active) {
        ImGui::TextColored(magenta, "%d / %d  (ACTIVE %.1fs)",
                           live.nitro_charges, live.nitro_max_charges, live.nitro_remaining);
    } else {
        ImGui::TextColored(live.enabled ? cyan : dim, "%d / %d",
                           live.nitro_charges, live.nitro_max_charges);
    }

    ImGui::Text("Pit Stop:");
    ImGui::SameLine();
    ImGui::TextColored(live.in_pit_zone ? cyan : dim, "%s",
                       live.in_pit_zone ? "REFUELING" : "TRACK");

    ImGui::Text("Speed scale:");
    ImGui::SameLine();
    ImGui::TextColored(live.speed_scale > 1.01f ? magenta : (live.speed_scale < 0.99f ? red : dim),
                       "%.2fx", live.speed_scale > 0.0f ? live.speed_scale : 1.0f);

    ImGui::Separator();
    RefreshPostProcessConfig();

    bool grading = g_grading_enabled.load(std::memory_order_relaxed);
    if (ImGui::Checkbox("Cyber-Street Grading (ON/OFF)", &grading)) {
        g_grading_enabled.store(grading, std::memory_order_relaxed);
        g_pp_user_override.store(true, std::memory_order_relaxed);
    }

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    float intensity = g_grading_intensity.load(std::memory_order_relaxed);
    if (ImGui::SliderFloat("Grading Intensity", &intensity, 0.0f, 1.0f, "%.2f")) {
        g_grading_intensity.store(std::clamp(intensity, 0.0f, 1.0f), std::memory_order_relaxed);
        g_pp_user_override.store(true, std::memory_order_relaxed);
    }

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    float neon = g_neon_boost.load(std::memory_order_relaxed);
    if (ImGui::SliderFloat("Neon / Highlights Boost", &neon, 0.0f, 1.0f, "%.2f")) {
        g_neon_boost.store(std::clamp(neon, 0.0f, 1.0f), std::memory_order_relaxed);
        g_pp_user_override.store(true, std::memory_order_relaxed);
    }

    bool reactive = g_reactive_pulse.load(std::memory_order_relaxed);
    if (ImGui::Checkbox("Reactive Nitro / Low Fuel Pulse", &reactive)) {
        g_reactive_pulse.store(reactive, std::memory_order_relaxed);
        g_pp_user_override.store(true, std::memory_order_relaxed);
    }
}

void FillPostProcess(PostProcessParams& out) {
    RefreshPostProcessConfig();
    if (!g_grading_enabled.load(std::memory_order_relaxed)) {
        out = PostProcessParams{};
        return;
    }

    const float elapsed = ElapsedSeconds();
    out.enabled = 1u;
    out.grading_intensity = std::clamp(g_grading_intensity.load(std::memory_order_relaxed), 0.0f, 1.0f);
    out.neon_boost = std::clamp(g_neon_boost.load(std::memory_order_relaxed), 0.0f, 1.0f);
    out.nitro_intensity = 0.0f;
    out.fuel_alert = 0.0f;
    out.time_sec = elapsed;

    if (!g_reactive_pulse.load(std::memory_order_relaxed)) {
        return;
    }

    NeoArcadeHudState st{};
    const bool preview = g_preview_enabled.load(std::memory_order_relaxed);
    if (preview) {
        st = BuildPreviewState(elapsed);
    } else {
        runtime_neo_arcade_hud_state(&st);
        if (!st.enabled || !st.race_active) {
            return;
        }
    }

    if (st.nitro_active) {
        const float dur = std::max(0.1f, st.nitro_duration);
        out.nitro_intensity = std::clamp(0.45f + 0.55f * (st.nitro_remaining / dur), 0.0f, 1.0f);
    }
    if (st.fuel_empty) {
        out.fuel_alert = 1.0f;
    } else if (st.fuel < 20.0f) {
        out.fuel_alert = std::clamp(0.40f + 0.60f * ((20.0f - st.fuel) / 20.0f), 0.40f, 1.0f);
    }
}

} // namespace BbNeoArcadeHud
