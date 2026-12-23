#pragma once

namespace hksr::vr {

struct BlitParamsCB {
    float uv_min_x = 0.0f;
    float uv_min_y = 0.0f;
    float uv_max_x = 1.0f;
    float uv_max_y = 1.0f;
    float flip_y = 0.0f;
    float srgb_to_linear = 0.0f;
    float preserve_alpha = 0.0f;
    float key_black_bg = 0.0f;
    float cursor_u0 = 0.0f;
    float cursor_v0 = 0.0f;
    float cursor_inv_w = 0.0f;
    float cursor_inv_h = 0.0f;
};

inline constexpr const char kYFlipBlitHlsl[] = R"(
Texture2D<float4> g_tex    : register(t0);
Texture2D<float4> g_cursor : register(t1);
SamplerState g_samp : register(s0);

cbuffer BlitParams : register(b0) {
    float4 g_uv_rect;      // (u0, v0, u1, v1)
    float  g_flip_y;       // > 0.5 -> flip V
    float  g_srgb_to_lin;  // > 0.5 -> decode sRGB to linear for _SRGB / OpenXR linear RTV
    float  g_keep_alpha;   // > 0.5 -> preserve source alpha
    float  g_key_bg;       // > 0.5 -> key untouched (0,0,0,255) backbuffer bg BEFORE filtering
    float4 g_cursor_rect;  // (u0, v0, inv_w, inv_h); inv_w > 0 enables native cursor overlay
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    float2 uv = float2((id == 1) ? 2.0 : 0.0, (id == 2) ? 2.0 : 0.0);
    VSOut o;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}

float SrgbToLinearCh(float s) {
    return (s <= 0.04045) ? (s / 12.92) : pow(max((s + 0.055) / 1.055, 0.0), 2.4);
}

float3 SrgbToLinear(float3 s) {
    return float3(SrgbToLinearCh(s.r), SrgbToLinearCh(s.g), SrgbToLinearCh(s.b));
}

float4 KeyHudTexel(int2 coord, int2 dims) {
    int2 p = clamp(coord, int2(0, 0), dims - int2(1, 1));
    float4 c = g_tex.Load(int3(p, 0));
    bool is_bg = (max(c.r, max(c.g, c.b)) < (0.5 / 255.0)) && (c.a > (254.5 / 255.0));
    return is_bg ? float4(0.0, 0.0, 0.0, 0.0) : c;
}

float4 SampleKeyedHud(float2 uv) {
    uint tw = 1, th = 1;
    g_tex.GetDimensions(tw, th);
    int2 dims = int2(tw, th);
    float2 pos = uv * float2(dims) - 0.5;
    int2 i0 = int2(floor(pos));
    float2 f = frac(pos);
    float4 c00 = KeyHudTexel(i0, dims);
    float4 c10 = KeyHudTexel(i0 + int2(1, 0), dims);
    float4 c01 = KeyHudTexel(i0 + int2(0, 1), dims);
    float4 c11 = KeyHudTexel(i0 + int2(1, 1), dims);
    return lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
}

float4 PSMainParam(VSOut i) : SV_Target {
    float2 uv = float2(
        lerp(g_uv_rect.x, g_uv_rect.z, i.uv.x),
        lerp(g_uv_rect.y, g_uv_rect.w, i.uv.y)
    );
    if (g_flip_y > 0.5) {
        uv.y = 1.0 - uv.y;
    }
    float4 c = (g_key_bg > 0.5) ? SampleKeyedHud(uv) : g_tex.Sample(g_samp, uv);
    float a = (g_keep_alpha > 0.5) ? saturate(c.a) : 1.0;
    float3 rgb;
    if (g_srgb_to_lin > 0.5) {
        if (g_keep_alpha > 0.5) {
            float3 srgb = saturate(c.rgb);
            float3 rgb_over = min(srgb, a);
            float3 rgb_add = max(srgb - a, 0.0);
            float3 straight = (a > 1e-4) ? saturate(rgb_over / a) : float3(0.0, 0.0, 0.0);
            rgb = a * SrgbToLinear(straight) + SrgbToLinear(rgb_add);
        } else {
            rgb = SrgbToLinear(saturate(c.rgb));
        }
    } else {
        rgb = c.rgb;
    }

    if (g_cursor_rect.z > 0.0 && g_cursor_rect.w > 0.0) {
        float2 cuv = (i.uv - g_cursor_rect.xy) * g_cursor_rect.zw;
        if (cuv.x >= 0.0 && cuv.x <= 1.0 && cuv.y >= 0.0 && cuv.y <= 1.0) {
            float4 cur = g_cursor.Sample(g_samp, cuv);
            float ca = saturate(cur.a);
            float3 cur_rgb = cur.rgb;
            if (g_srgb_to_lin > 0.5) {
                float3 cs = (ca > 1e-4) ? saturate(cur_rgb / ca) : float3(0.0, 0.0, 0.0);
                cur_rgb = ca * SrgbToLinear(cs);
            }
            rgb = cur_rgb + rgb * (1.0 - ca);
            a = ca + a * (1.0 - ca);
        }
    }
    return float4(rgb, a);
}
)";

} // namespace hksr::vr
