// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#version 450

layout (location = 0) in vec2 uv;
layout (location = 0) out vec4 color;

layout (binding = 0) uniform sampler2D texSampler;

layout (push_constant) uniform settings {
    float gamma;
    bool hdr;
    bool srgb_input;
    float hdr_peak; // bbport: nits the display shows at most (0: the picture as it is)
    float hdr_gain; // bbport: brightness factor
    uint neo_enabled;
    float neo_grading;
    float neo_neon;
    float neo_nitro;
    float neo_fuel_alert;
    float neo_time;
    float neo_pad;
} pp;

// SMPTE ST 2084 (PQ): code value <-> nits
const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
vec3 pq_to_nits(vec3 e) {
    const vec3 p = pow(clamp(e, 0.0, 1.0), vec3(1.0 / m2));
    return 10000.0 * pow(max(p - c1, 0.0) / (c2 - c3 * p), vec3(1.0 / m1));
}
vec3 nits_to_pq(vec3 l) {
    const vec3 y = pow(clamp(l / 10000.0, 0.0, 1.0), vec3(m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), vec3(m2));
}

// The game's PQ picture scaled, then rolled off above 75% of the peak so that nothing past the
// display's brightest clips (the brightest channel decides, so hues stay).
vec3 fit_hdr(vec3 e) {
    vec3 l = pq_to_nits(e) * pp.hdr_gain;
    if (pp.hdr_peak > 0.0) {
        const float peak = pp.hdr_peak, knee = 0.75 * peak;
        const float m = max(max(l.r, l.g), l.b);
        if (m > knee) {
            const float fitted = knee + (peak - knee) * (1.0 - exp(-(m - knee) / (peak - knee)));
            l *= fitted / m;
        }
    }
    return nits_to_pq(l);
}

const float cutoff = 0.0031308, a = 1.055, b = 0.055, d = 12.92;
vec3 gamma(vec3 rgb) {
    return mix(
        a * pow(rgb, vec3(1.0 / (2.4 + 1.0 - pp.gamma))) - b,
        d * rgb / pp.gamma,
        lessThan(rgb, vec3(cutoff))
    );
}

// Exact inverse of gamma() at unit gamma, for buffers that are sRGB encoded but must be sampled
// through a UNORM view because Vulkan has no sRGB variant of the 10-bit format.
vec3 degamma(vec3 rgb) {
    return mix(
        pow(max(rgb + b, 0.0) / a, vec3(2.4)),
        rgb / d,
        lessThan(rgb, vec3(d * cutoff))
    );
}

vec3 sample_display_sdr(vec2 sample_uv) {
    vec3 s = texture(texSampler, sample_uv).rgb;
    if (pp.srgb_input) s = degamma(s);
    return gamma(s);
}

vec3 apply_cyber_street(vec3 c, vec2 sample_uv, bool is_hdr) {
    const float luma_w_r = 0.2126, luma_w_g = 0.7152, luma_w_b = 0.0722;
    const vec3 luma_w = vec3(luma_w_r, luma_w_g, luma_w_b);
    vec3 out_c = c;

    // 1. Selective luminance pseudo-bloom (emissive lights, sparks, neons).
    if (pp.neo_neon > 0.001) {
        const vec2 texel = 2.5 / vec2(textureSize(texSampler, 0));
        vec3 acc = vec3(0.0);
        const vec2 offsets[4] = vec2[4](
            vec2( texel.x,  texel.y),
            vec2(-texel.x,  texel.y),
            vec2( texel.x, -texel.y),
            vec2(-texel.x, -texel.y)
        );
        for (int i = 0; i < 4; ++i) {
            vec2 tuv = clamp(sample_uv + offsets[i], vec2(0.0), vec2(1.0));
            vec3 tap = is_hdr ? texture(texSampler, tuv).rgb : sample_display_sdr(tuv);
            float tl = dot(tap, luma_w);
            float mx = max(max(tap.r, tap.g), tap.b);
            float mn = min(min(tap.r, tap.g), tap.b);
            float sat = mx > 0.001 ? (mx - mn) / mx : 0.0;
            // Bias toward bright highlights and saturated emissive sources.
            float mask = smoothstep(0.62, 0.96, tl) * (0.65 + 0.75 * sat);
            acc += tap * mask;
        }
        vec3 bloom = (acc * 0.25) * (pp.neo_neon * 0.55);
        // Soft roll-off near peak so highlights glow without hard clipping.
        vec3 headroom = max(vec3(1.0) - out_c * 0.65, vec3(0.15));
        out_c += bloom * headroom;
    }

    // 2. Cyber-Street grading: deeper asphalt shadows + cool/warm split-toning.
    if (pp.neo_grading > 0.001) {
        float l = dot(clamp(out_c, 0.0, 1.0), luma_w);
        // Gentle toe darken for shadows/mid-dark asphalt, preserving mid/high visibility.
        float toe = smoothstep(0.52, 0.0, l) * 0.14;
        vec3 graded = out_c * (1.0 - toe);

        // Cool deep indigo/cyan shadows, warm amber/magenta sunset highlights.
        float shadow_w = pow(clamp(1.0 - l, 0.0, 1.0), 1.35);
        float high_w = pow(clamp(l, 0.0, 1.0), 1.25);
        vec3 shadow_tint = vec3(0.84, 0.94, 1.15);
        vec3 high_tint = vec3(1.12, 0.96, 1.04);
        graded *= mix(vec3(1.0), shadow_tint, shadow_w * 0.58);
        graded *= mix(vec3(1.0), high_tint, high_w * 0.45);

        // Mild saturation lift weighted away from near-whites.
        float gl = dot(graded, luma_w);
        float sat_boost = 0.14 * (1.0 - smoothstep(0.78, 1.0, gl) * 0.6);
        graded = mix(vec3(gl), graded, 1.0 + sat_boost);

        out_c = mix(out_c, clamp(graded, 0.0, 1.0), pp.neo_grading);
    }

    // 3. Reactive outer-edge vignette (Nitro cyan/magenta, Low Fuel red).
    if (pp.neo_nitro > 0.001 || pp.neo_fuel_alert > 0.001) {
        vec2 centered = sample_uv - vec2(0.5);
        float edge = smoothstep(0.38, 0.80, length(centered));

        if (pp.neo_nitro > 0.001) {
            float pulse = 0.72 + 0.28 * sin(pp.neo_time * 14.0);
            float n = pp.neo_nitro * pulse;
            float side = smoothstep(-0.35, 0.35, centered.x);
            vec3 nitro_col = mix(vec3(0.0, 0.94, 1.0), vec3(1.0, 0.16, 0.43), side);
            // Subtle contrast/saturation punch during Nitro.
            float nl = dot(out_c, luma_w);
            out_c = mix(vec3(nl), out_c, 1.0 + 0.12 * pp.neo_nitro);
            out_c = mix(out_c, out_c + nitro_col * 0.24, edge * n);
        }

        if (pp.neo_fuel_alert > 0.001) {
            float pulse = 0.55 + 0.45 * sin(pp.neo_time * 9.0);
            float f = pp.neo_fuel_alert * pulse;
            vec3 alert_col = vec3(1.0, 0.18, 0.30);
            out_c = mix(out_c, mix(out_c, alert_col, 0.34), edge * f);
        }
    }

    return clamp(out_c, 0.0, 1.0);
}

void main() {
    vec4 color_linear = texture(texSampler, uv);
    if (pp.hdr) {
        color = color_linear;
        if (pp.hdr_peak > 0.0 || pp.hdr_gain != 1.0) {
            color.rgb = fit_hdr(color_linear.rgb);
        }
        if (pp.neo_enabled != 0u) {
            color.rgb = apply_cyber_street(color.rgb, uv, true);
        }
    } else {
        if (pp.srgb_input) color_linear.rgb = degamma(color_linear.rgb);
        color = vec4(gamma(color_linear.rgb), color_linear.a);
        if (pp.neo_enabled != 0u) {
            color.rgb = apply_cyber_street(color.rgb, uv, false);
        }
    }
}
