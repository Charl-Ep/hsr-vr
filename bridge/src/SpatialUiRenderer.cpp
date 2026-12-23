#include "SpatialUiRenderer.hpp"
#include <hksr_vr/VrPresets.hpp>

#include <d3dcompiler.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace hksr::vr::bridge {
namespace {

using Microsoft::WRL::ComPtr;

struct CtrlVertex {
    float pos[3];
    float norm[3];
    float uv[2];
    float col[4];
};

struct CtrlCbData {
    float mvp[16];
    float model[16];
    float tint[4];
    float params[4];      // x=use_tex (0/1), y=lit (0/1), z=rim_boost, w=mode (0=mesh, 1=fading_ray, 2=spatial_quad)
    float extra[4];       // x=srgb_to_linear (0/1), y=key_black_bg (0/1), z=flip_y (0/1), w=unused
    float uv_rect[4];     // (u0, v0, u1, v1) source sub-rect for spatial_quad
    float cursor_rect[4]; // (cu0, cv0, cinv_w, cinv_h) native HCURSOR overlay rect in quad UV space
};

constexpr const char kCtrlHlsl[] = R"(
cbuffer CtrlCB : register(b0) {
    float4x4 g_mvp;
    float4x4 g_model;
    float4   g_tint;
    float4   g_params;
    float4   g_extra;
    float4   g_uv_rect;
    float4   g_cursor_rect;
};
Texture2D g_tex    : register(t0);
Texture2D g_cursor : register(t1);
SamplerState g_samp : register(s0);
struct VSIn {
    float3 pos  : POSITION;
    float3 norm : NORMAL;
    float2 uv   : TEXCOORD0;
    float4 col  : COLOR;
};
struct VSOut {
    float4 pos   : SV_Position;
    float3 wnorm : NORMAL;
    float2 uv    : TEXCOORD0;
    float4 col   : COLOR;
};
VSOut VSMain(VSIn i) {
    VSOut o;
    o.pos = mul(g_mvp, float4(i.pos, 1.0));
    o.wnorm = normalize(mul((float3x3)g_model, i.norm));
    o.uv = i.uv;
    o.col = i.col;
    return o;
}
float SrgbToLinCh(float s) {
    return (s <= 0.04045) ? (s / 12.92) : pow(max((s + 0.055) / 1.055, 0.0), 2.4);
}
float3 SrgbToLin(float3 s) {
    return float3(SrgbToLinCh(s.r), SrgbToLinCh(s.g), SrgbToLinCh(s.b));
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
float4 PSMain(VSOut i) : SV_Target {
    if (g_params.w > 0.5 && g_params.w < 1.5) {
        float dist_from_center = abs(i.uv.y - 0.5) * 2.0;
        float core = exp(-dist_from_center * dist_from_center * 5.0);
        float tip_in = smoothstep(0.0, 0.05, i.uv.x);
        float tail_out = 1.0 - smoothstep(0.14, 0.98, i.uv.x);
        float a = saturate(i.col.a * g_tint.a * core * tip_in * tail_out);
        float3 rgb = lerp(i.col.rgb, float3(1.0, 1.0, 1.0), core * 0.45) * g_tint.rgb;
        if (g_extra.x > 0.5) {
            rgb = SrgbToLin(saturate(rgb));
        }
        return float4(rgb * a, a);
    }

    if (g_params.w > 1.5) {
        float2 suv = float2(
            lerp(g_uv_rect.x, g_uv_rect.z, i.uv.x),
            lerp(g_uv_rect.y, g_uv_rect.w, i.uv.y)
        );
        if (g_extra.z > 0.5) {
            suv.y = 1.0 - suv.y;
        }
        float4 c = (g_extra.y > 0.5) ? SampleKeyedHud(suv) : g_tex.Sample(g_samp, suv);
        float a = saturate(c.a * g_tint.a);
        float3 rgb;
        if (g_extra.x > 0.5) {
            float3 srgb = saturate(c.rgb);
            float3 rgb_over = min(srgb, a);
            float3 rgb_add = max(srgb - a, 0.0);
            float3 straight = (a > 1e-4) ? saturate(rgb_over / a) : float3(0.0, 0.0, 0.0);
            rgb = a * SrgbToLin(straight) + SrgbToLin(rgb_add);
        } else {
            rgb = c.rgb;
        }
        rgb *= g_tint.rgb;

        if (g_cursor_rect.z > 0.0 && g_cursor_rect.w > 0.0) {
            float2 cuv = (i.uv - g_cursor_rect.xy) * g_cursor_rect.zw;
            if (cuv.x >= 0.0 && cuv.x <= 1.0 && cuv.y >= 0.0 && cuv.y <= 1.0) {
                float4 cur = g_cursor.Sample(g_samp, cuv);
                float ca = saturate(cur.a);
                float3 cur_rgb = cur.rgb;
                if (g_extra.x > 0.5) {
                    float3 cs = (ca > 1e-4) ? saturate(cur_rgb / ca) : float3(0.0, 0.0, 0.0);
                    cur_rgb = ca * SrgbToLin(cs);
                }
                rgb = cur_rgb + rgb * (1.0 - ca);
                a = ca + a * (1.0 - ca);
            }
        }
        return float4(rgb, a);
    }

    // Mode 0: Lit Quest 3 Touch Plus controller mesh (UNORM sRGB texture -> single decode when g_extra.x > 0.5!)
    float4 base = i.col;
    if (g_params.x > 0.5) {
        float4 t = g_tex.Sample(g_samp, i.uv);
        base.rgb *= t.rgb;
        base.a *= t.a;
    }
    float3 rgb = base.rgb * g_tint.rgb;
    float alpha = saturate(base.a * g_tint.a);
    if (g_extra.x > 0.5) {
        rgb = SrgbToLin(saturate(rgb));
    }
    if (g_params.y > 0.5) {
        float3 n = normalize(i.wnorm);
        float3 key_dir = normalize(float3(0.35, 0.85, 0.40));
        float ndl = saturate(dot(n, key_dir));
        float hemi = 0.55 + 0.45 * n.y;
        float shade = 0.38 * hemi + 0.72 * ndl;
        rgb = rgb * shade;
        if (g_params.z > 0.01) {
            rgb += float3(0.04, 0.30, 0.48) * g_params.z * (0.35 + 0.65 * saturate(n.y));
        }
    }
    return float4(rgb * alpha, alpha);
}
)";

void AppendBox(std::vector<CtrlVertex>& v, float cx, float cy, float cz,
               float hx, float hy, float hz, const float c[4]) {
    const float p[8][3] = {
        {cx - hx, cy - hy, cz - hz}, {cx + hx, cy - hy, cz - hz},
        {cx + hx, cy + hy, cz - hz}, {cx - hx, cy + hy, cz - hz},
        {cx - hx, cy - hy, cz + hz}, {cx + hx, cy - hy, cz + hz},
        {cx + hx, cy + hy, cz + hz}, {cx - hx, cy + hy, cz + hz},
    };
    const int faces[6][4] = {
        {0, 1, 2, 3}, {5, 4, 7, 6}, {4, 0, 3, 7},
        {1, 5, 6, 2}, {3, 2, 6, 7}, {4, 5, 1, 0},
    };
    const float normals[6][3] = {
        {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, {-1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},  {0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, 0.0f},
    };
    for (int f = 0; f < 6; ++f) {
        const int i0 = faces[f][0], i1 = faces[f][1], i2 = faces[f][2], i3 = faces[f][3];
        auto push = [&](int idx) {
            CtrlVertex cv{};
            std::memcpy(cv.pos, p[idx], sizeof(cv.pos));
            std::memcpy(cv.norm, normals[f], sizeof(cv.norm));
            std::memcpy(cv.col, c, sizeof(cv.col));
            v.push_back(cv);
        };
        push(i0); push(i1); push(i2);
        push(i0); push(i2); push(i3);
    }
}

std::wstring QuerySteamPathFromRegistry() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return {};
    wchar_t buf[MAX_PATH]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    std::wstring res;
    if (RegQueryValueExW(key, L"SteamPath", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        res = buf;
        for (wchar_t& ch : res) {
            if (ch == L'/')
                ch = L'\\';
        }
    }
    RegCloseKey(key);
    return res;
}

std::filesystem::path FindQuest3ModelDir(bool is_right) {
    const std::wstring sub = is_right ? L"oculus_quest_plus_controller_right" : L"oculus_quest_plus_controller_left";
    std::vector<std::filesystem::path> candidates;

    wchar_t exe_buf[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
        const auto exe_dir = std::filesystem::path(exe_buf).parent_path();
        candidates.push_back(exe_dir / L"assets" / sub);
        candidates.push_back(exe_dir / sub);
    }
    const std::wstring reg_steam = QuerySteamPathFromRegistry();
    if (!reg_steam.empty()) {
        candidates.push_back(std::filesystem::path(reg_steam) / L"steamapps" / L"common" / L"SteamVR" / L"resources" /
                             L"rendermodels" / sub);
    }
    candidates.push_back(std::filesystem::path(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\resources\\rendermodels") / sub);
    candidates.push_back(std::filesystem::path(L"C:\\Program Files\\Steam\\steamapps\\common\\SteamVR\\resources\\rendermodels") / sub);
    candidates.push_back(std::filesystem::path(L"D:\\SteamLibrary\\steamapps\\common\\SteamVR\\resources\\rendermodels") / sub);

    for (const auto& dir : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(dir / (sub + L".obj"), ec))
            return dir;
    }
    return {};
}

// L5: All WIC ComPtrs live inside an inner scope destroyed strictly BEFORE CoUninitialize().
// Texture uses DXGI_FORMAT_R8G8B8A8_UNORM so the shader performs one sRGB->Linear decode.
bool LoadPngToD3d11Texture(ID3D11Device* dev, const std::filesystem::path& png_path,
                           ComPtr<ID3D11Texture2D>& out_tex, ComPtr<ID3D11ShaderResourceView>& out_srv) {
    if (!dev)
        return false;
    std::error_code ec;
    if (!std::filesystem::exists(png_path, ec))
        return false;

    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool did_co_init = SUCCEEDED(co_hr);
    UINT w = 0, h = 0;
    std::vector<std::uint8_t> pixels;
    bool decoded = false;
    {
        ComPtr<IWICImagingFactory> fac;
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> conv;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac))) &&
            SUCCEEDED(fac->CreateDecoderFromFilename(png_path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &frame)) &&
            SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 &&
            SUCCEEDED(fac->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr,
                                       0.0, WICBitmapPaletteTypeCustom))) {
            pixels.resize(static_cast<std::size_t>(w) * h * 4u);
            decoded = SUCCEEDED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(pixels.size()), pixels.data()));
        }
    }
    if (did_co_init)
        CoUninitialize();
    if (!decoded)
        return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{pixels.data(), w * 4u, 0};
    if (FAILED(dev->CreateTexture2D(&td, &init, &out_tex)) || !out_tex ||
        FAILED(dev->CreateShaderResourceView(out_tex.Get(), nullptr, &out_srv)) || !out_srv) {
        out_tex.Reset();
        out_srv.Reset();
        return false;
    }
    return true;
}

bool LoadQuest3TouchPlusObjToAimSpace(const std::filesystem::path& obj_path, bool is_right,
                                      std::vector<CtrlVertex>& out_verts) {
    std::ifstream in(obj_path, std::ios::in);
    if (!in.is_open())
        return false;

    std::vector<Vec3> pos_list, norm_list;
    std::vector<float> uv_u, uv_v;
    pos_list.reserve(6000);
    norm_list.reserve(6000);
    uv_u.reserve(6500);
    uv_v.reserve(6500);
    out_verts.clear();
    out_verts.reserve(30000);

    const float ox = is_right ? -0.007f : 0.007f;
    const float oy = -0.03894766f;
    const float oz = 0.00949694f;
    constexpr float kRad = 39.4f * 3.14159265358979323846f / 180.0f;
    const float c = std::cos(kRad);
    const float s = std::sin(kRad);

    auto xform_pos = [&](const Vec3& p) -> Vec3 {
        const float x = p.x - ox, y = p.y - oy, z = p.z - oz;
        return {x, y * c - z * s, y * s + z * c};
    };
    auto xform_norm = [&](const Vec3& n) -> Vec3 {
        return Normalize(Vec3{n.x, n.y * c - n.z * s, n.y * s + n.z * c});
    };

    auto parse_idx = [](const char*& s_ptr, int& v_i, int& vt_i, int& vn_i) {
        v_i = vt_i = vn_i = 0;
        while (*s_ptr == ' ' || *s_ptr == '\t')
            ++s_ptr;
        if (*s_ptr == '\0' || *s_ptr == '\r' || *s_ptr == '\n')
            return false;
        char* end = nullptr;
        v_i = static_cast<int>(std::strtol(s_ptr, &end, 10));
        s_ptr = end;
        if (*s_ptr == '/') {
            ++s_ptr;
            if (*s_ptr != '/') {
                vt_i = static_cast<int>(std::strtol(s_ptr, &end, 10));
                s_ptr = end;
            }
            if (*s_ptr == '/') {
                ++s_ptr;
                vn_i = static_cast<int>(std::strtol(s_ptr, &end, 10));
                s_ptr = end;
            }
        }
        return v_i != 0;
    };

    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 3)
            continue;
        if (line[0] == 'v' && line[1] == ' ') {
            float x = 0, y = 0, z = 0;
            if (sscanf_s(line.c_str() + 2, "%f %f %f", &x, &y, &z) == 3)
                pos_list.push_back(xform_pos({x, y, z}));
        } else if (line[0] == 'v' && line[1] == 'n' && line[2] == ' ') {
            float x = 0, y = 1, z = 0;
            if (sscanf_s(line.c_str() + 3, "%f %f %f", &x, &y, &z) == 3)
                norm_list.push_back(xform_norm({x, y, z}));
        } else if (line[0] == 'v' && line[1] == 't' && line[2] == ' ') {
            float u = 0, v = 0;
            if (sscanf_s(line.c_str() + 3, "%f %f", &u, &v) >= 2) {
                uv_u.push_back(u);
                uv_v.push_back(1.0f - v);
            }
        } else if (line[0] == 'f' && line[1] == ' ') {
            const char* ptr = line.c_str() + 2;
            CtrlVertex poly[8]{};
            int count = 0;
            int vi = 0, vti = 0, vni = 0;
            while (count < 8 && parse_idx(ptr, vi, vti, vni)) {
                const int pi = (vi > 0) ? (vi - 1) : (static_cast<int>(pos_list.size()) + vi);
                if (pi < 0 || pi >= static_cast<int>(pos_list.size()))
                    break;
                CtrlVertex cv{};
                cv.pos[0] = pos_list[pi].x;
                cv.pos[1] = pos_list[pi].y;
                cv.pos[2] = pos_list[pi].z;
                if (vni != 0) {
                    const int ni = (vni > 0) ? (vni - 1) : (static_cast<int>(norm_list.size()) + vni);
                    if (ni >= 0 && ni < static_cast<int>(norm_list.size())) {
                        cv.norm[0] = norm_list[ni].x;
                        cv.norm[1] = norm_list[ni].y;
                        cv.norm[2] = norm_list[ni].z;
                    } else {
                        cv.norm[1] = 1.0f;
                    }
                } else {
                    cv.norm[1] = 1.0f;
                }
                if (vti != 0) {
                    const int ti = (vti > 0) ? (vti - 1) : (static_cast<int>(uv_u.size()) + vti);
                    if (ti >= 0 && ti < static_cast<int>(uv_u.size())) {
                        cv.uv[0] = uv_u[ti];
                        cv.uv[1] = uv_v[ti];
                    }
                }
                cv.col[0] = cv.col[1] = cv.col[2] = cv.col[3] = 1.0f;
                poly[count++] = cv;
            }
            for (int k = 1; k + 1 < count; ++k) {
                out_verts.push_back(poly[0]);
                out_verts.push_back(poly[k]);
                out_verts.push_back(poly[k + 1]);
            }
        }
    }
    return !out_verts.empty();
}

void BuildQuest3FallbackMeshAimSpace(std::vector<CtrlVertex>& verts, bool is_right) {
    verts.clear();
    const float shell_c[4] = {0.86f, 0.87f, 0.90f, 0.96f};
    const float face_c[4] = {0.10f, 0.11f, 0.13f, 0.98f};
    const float stick_c[4] = {0.18f, 0.20f, 0.24f, 0.98f};
    const float trig_c[4] = {0.22f, 0.24f, 0.28f, 0.96f};
    const float sign = is_right ? -1.0f : 1.0f;
    AppendBox(verts, 0.0f, -0.028f, 0.082f, 0.016f, 0.022f, 0.044f, shell_c);
    AppendBox(verts, sign * 0.004f, 0.004f, 0.044f, 0.026f, 0.010f, 0.030f, face_c);
    AppendBox(verts, -sign * 0.006f, 0.017f, 0.042f, 0.008f, 0.006f, 0.008f, stick_c);
    AppendBox(verts, 0.0f, -0.014f, 0.032f, 0.009f, 0.012f, 0.011f, trig_c);
}

std::uint64_t Fnv1aUpdate(std::uint64_t h, const void* data, std::size_t n) noexcept {
    const auto* b = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < n; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

std::uint64_t Fnv1aStr(std::uint64_t h, const std::wstring& s) noexcept {
    return Fnv1aUpdate(h, s.data(), s.size() * sizeof(wchar_t));
}

D2D1_COLOR_F Rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, float a = 1.0f) noexcept {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

void DrawVectorIcon(ID2D1RenderTarget* rt, ID2D1Factory* fac, ID2D1SolidColorBrush* br,
                    UiIconKind icon, float cx, float cy, float radius) noexcept {
    if (!rt || !br || radius <= 1.0f)
        return;
    const float sw = std::max(1.8f, radius * 0.14f);

    switch (icon) {
    case UiIconKind::Gamepad: {
        // Sleek rounded gamepad silhouette + D-pad cross + 2 action dots
        const D2D1_ROUNDED_RECT body{
            D2D1::RectF(cx - radius * 0.78f, cy - radius * 0.44f, cx + radius * 0.78f, cy + radius * 0.44f),
            radius * 0.36f, radius * 0.36f};
        rt->DrawRoundedRectangle(body, br, sw);
        // Left D-pad cross
        const float dx = cx - radius * 0.34f;
        const float dp = radius * 0.20f;
        rt->DrawLine(D2D1::Point2F(dx - dp, cy), D2D1::Point2F(dx + dp, cy), br, sw * 0.95f);
        rt->DrawLine(D2D1::Point2F(dx, cy - dp), D2D1::Point2F(dx, cy + dp), br, sw * 0.95f);
        // Right action buttons (2 crisp dots)
        const float ax = cx + radius * 0.34f;
        const float dot_r = std::max(1.8f, radius * 0.105f);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ax - radius * 0.12f, cy + radius * 0.08f), dot_r, dot_r), br);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ax + radius * 0.12f, cy - radius * 0.08f), dot_r, dot_r), br);
        break;
    }
    case UiIconKind::LockClosed:
    case UiIconKind::LockOpen: {
        const bool locked = (icon == UiIconKind::LockClosed);
        // Padlock body
        const D2D1_ROUNDED_RECT body{
            D2D1::RectF(cx - radius * 0.54f, cy - radius * 0.06f, cx + radius * 0.54f, cy + radius * 0.68f),
            radius * 0.14f, radius * 0.14f};
        if (locked) {
            rt->DrawRoundedRectangle(body, br, sw);
        } else {
            rt->DrawRoundedRectangle(body, br, sw);
        }
        // Keyhole dot
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + radius * 0.30f), radius * 0.11f, radius * 0.11f), br);
        // Shackle arc via PathGeometry
        if (fac) {
            ComPtr<ID2D1PathGeometry> geo;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(fac->CreatePathGeometry(&geo)) && SUCCEEDED(geo->Open(&sink))) {
                const float sh_r = radius * 0.33f;
                const float sh_top_y = cy - radius * 0.36f;
                const float sh_bot_y = cy - radius * 0.06f;
                if (locked) {
                    sink->BeginFigure(D2D1::Point2F(cx - sh_r, sh_bot_y), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx - sh_r, sh_top_y));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + sh_r, sh_top_y), D2D1::SizeF(sh_r, sh_r),
                                                  0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->AddLine(D2D1::Point2F(cx + sh_r, sh_bot_y));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                } else {
                    // Open shackle lifted slightly on right side
                    sink->BeginFigure(D2D1::Point2F(cx - sh_r, sh_bot_y), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx - sh_r, sh_top_y - radius * 0.08f));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + sh_r, sh_top_y - radius * 0.08f),
                                                  D2D1::SizeF(sh_r, sh_r), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                                  D2D1_ARC_SIZE_SMALL));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                }
                sink->Close();
                rt->DrawGeometry(geo.Get(), br, sw);
            }
        }
        break;
    }
    case UiIconKind::Gear: {
        // 8-tooth precision vector gear
        const float r_ring = radius * 0.50f;
        const float r_inner = radius * 0.24f;
        const float r_tooth_in = radius * 0.54f;
        const float r_tooth_out = radius * 0.78f;
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r_ring, r_ring), br, sw * 1.05f);
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r_inner, r_inner), br, sw * 0.85f);
        constexpr float kPi2 = 6.28318530717958647692f;
        for (int i = 0; i < 8; ++i) {
            const float a = (static_cast<float>(i) / 8.0f) * kPi2;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            rt->DrawLine(D2D1::Point2F(cx + ca * r_tooth_in, cy + sa * r_tooth_in),
                         D2D1::Point2F(cx + ca * r_tooth_out, cy + sa * r_tooth_out), br, sw * 1.45f);
        }
        break;
    }
    case UiIconKind::TabCamera: {
        // Eye / camera lens icon
        const D2D1_ROUNDED_RECT box{
            D2D1::RectF(cx - radius * 0.75f, cy - radius * 0.45f, cx + radius * 0.75f, cy + radius * 0.55f),
            radius * 0.18f, radius * 0.18f};
        rt->DrawRoundedRectangle(box, br, sw);
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + radius * 0.05f), radius * 0.27f, radius * 0.27f), br, sw);
        rt->DrawLine(D2D1::Point2F(cx - radius * 0.28f, cy - radius * 0.62f),
                     D2D1::Point2F(cx + radius * 0.28f, cy - radius * 0.62f), br, sw);
        break;
    }
    case UiIconKind::TabDisplay: {
        // Monitor / display frame + stand
        const D2D1_ROUNDED_RECT scr{
            D2D1::RectF(cx - radius * 0.76f, cy - radius * 0.56f, cx + radius * 0.76f, cy + radius * 0.34f),
            radius * 0.14f, radius * 0.14f};
        rt->DrawRoundedRectangle(scr, br, sw);
        rt->DrawLine(D2D1::Point2F(cx, cy + radius * 0.34f), D2D1::Point2F(cx, cy + radius * 0.64f), br, sw);
        rt->DrawLine(D2D1::Point2F(cx - radius * 0.38f, cy + radius * 0.64f),
                     D2D1::Point2F(cx + radius * 0.38f, cy + radius * 0.64f), br, sw);
        break;
    }
    case UiIconKind::TabControls: {
        DrawVectorIcon(rt, fac, br, UiIconKind::Gamepad, cx, cy, radius);
        break;
    }
    case UiIconKind::TabSystem: {
        // Globe / language icon
        const float r = radius * 0.68f;
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), br, sw);
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.45f, r), br, sw * 0.85f);
        rt->DrawLine(D2D1::Point2F(cx - r, cy), D2D1::Point2F(cx + r, cy), br, sw * 0.85f);
        break;
    }
    case UiIconKind::RecenterCrosshair: {
        const float r = radius * 0.55f;
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), br, sw);
        rt->DrawLine(D2D1::Point2F(cx - radius * 0.95f, cy), D2D1::Point2F(cx - r * 0.45f, cy), br, sw);
        rt->DrawLine(D2D1::Point2F(cx + r * 0.45f, cy), D2D1::Point2F(cx + radius * 0.95f, cy), br, sw);
        rt->DrawLine(D2D1::Point2F(cx, cy - radius * 0.95f), D2D1::Point2F(cx, cy - r * 0.45f), br, sw);
        rt->DrawLine(D2D1::Point2F(cx, cy + r * 0.45f), D2D1::Point2F(cx, cy + radius * 0.95f), br, sw);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius * 0.14f, radius * 0.14f), br);
        break;
    }
    case UiIconKind::None:
    default:
        break;
    }
}

} // namespace

SpatialUiRenderer::~SpatialUiRenderer() {
    Shutdown();
}

bool SpatialUiRenderer::InitD2dFactories() noexcept {
    ReleaseD2dFactories();
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    com_initialized_ = SUCCEEDED(co_hr);

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_factory_))) ||
        !wic_factory_) {
        return false;
    }
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.GetAddressOf())) || !d2d_factory_)
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf()))) ||
        !dwrite_factory_) {
        return false;
    }

    auto make_fmt = [&](float size_px, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT halign,
                        DWRITE_PARAGRAPH_ALIGNMENT valign, ComPtr<IDWriteTextFormat>& out_tf,
                        bool word_wrap = false) {
        if (SUCCEEDED(dwrite_factory_->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                        DWRITE_FONT_STRETCH_NORMAL, size_px, L"", &out_tf)) &&
            out_tf) {
            out_tf->SetTextAlignment(halign);
            out_tf->SetParagraphAlignment(valign);
            out_tf->SetWordWrapping(word_wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            out_tf->SetTrimming(&trim, nullptr);
        }
    };

    make_fmt(28.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_title_);
    make_fmt(21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, tf_section_);
    make_fmt(19.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_body_);
    make_fmt(19.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_body_center_);
    make_fmt(15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, tf_small_, true);
    make_fmt(16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_small_center_);
    make_fmt(19.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_value_);
    make_fmt(34.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_overlay_title_);
    make_fmt(22.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tf_overlay_sub_, true);
    return tf_title_ != nullptr && tf_body_center_ != nullptr;
}

void SpatialUiRenderer::ReleaseD2dFactories() noexcept {
    tf_title_.Reset();
    tf_section_.Reset();
    tf_body_.Reset();
    tf_body_center_.Reset();
    tf_small_.Reset();
    tf_small_center_.Reset();
    tf_value_.Reset();
    tf_overlay_title_.Reset();
    tf_overlay_sub_.Reset();
    dwrite_factory_.Reset();
    d2d_factory_.Reset();
    wic_factory_.Reset();
    if (com_initialized_) {
        CoUninitialize();
        com_initialized_ = false;
    }
}

bool SpatialUiRenderer::CreateD2dPanelTexture(D2dPanelTexture& out, std::uint32_t w, std::uint32_t h) {
    DestroyD2dPanelTexture(out);
    if (!dev_ || !wic_factory_ || !d2d_factory_ || w == 0 || h == 0)
        return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 0;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &out.tex)) || !out.tex)
        return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = td.Format;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0;
    srvd.Texture2D.MipLevels = static_cast<UINT>(-1);
    if (FAILED(dev_->CreateShaderResourceView(out.tex.Get(), &srvd, &out.srv)) || !out.srv) {
        out.tex.Reset();
        return false;
    }

    if (FAILED(wic_factory_->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &out.wic_bmp)) ||
        !out.wic_bmp) {
        DestroyD2dPanelTexture(out);
        return false;
    }

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if (FAILED(d2d_factory_->CreateWicBitmapRenderTarget(out.wic_bmp.Get(), props, &out.rt)) || !out.rt) {
        DestroyD2dPanelTexture(out);
        return false;
    }
    out.rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    out.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    out.bgra_scratch.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    out.width = w;
    out.height = h;
    out.last_hash = 0;
    out.initialized = true;
    return true;
}

void SpatialUiRenderer::DestroyD2dPanelTexture(D2dPanelTexture& p) noexcept {
    p.rt.Reset();
    p.wic_bmp.Reset();
    p.bgra_scratch.clear();
    p.bgra_scratch.shrink_to_fit();
    p.srv.Reset();
    p.tex.Reset();
    p.width = 0;
    p.height = 0;
    p.last_hash = 0;
    p.initialized = false;
}

void SpatialUiRenderer::BuildReticleTexture() noexcept {
    reticle_srv_.Reset();
    reticle_tex_.Reset();
    if (!dev_)
        return;

    constexpr int W = 32;
    constexpr int H = 32;
    std::uint8_t rgba[W * H * 4]{};
    const float cx = (W - 1) * 0.5f;
    const float cy = (H - 1) * 0.5f;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float dx = static_cast<float>(x) - cx;
            const float dy = static_cast<float>(y) - cy;
            const float r = std::sqrt(dx * dx + dy * dy);
            float out_r = 0.0f, out_g = 0.0f, out_b = 0.0f, out_a = 0.0f;
            auto over = [&](float sr, float sg, float sb, float sa) {
                sa = std::clamp(sa, 0.0f, 1.0f);
                out_r = sr * sa + out_r * (1.0f - sa);
                out_g = sg * sa + out_g * (1.0f - sa);
                out_b = sb * sa + out_b * (1.0f - sa);
                out_a = sa + out_a * (1.0f - sa);
            };
            const float dark_d = std::abs(r - 11.0f);
            if (dark_d < 3.0f)
                over(12.0f / 255.0f, 18.0f / 255.0f, 28.0f / 255.0f,
                     std::clamp(1.0f - (dark_d - 1.4f) / 1.4f, 0.0f, 0.92f));
            if (dark_d < 2.2f)
                over(1.0f, 1.0f, 1.0f, std::clamp(1.0f - (dark_d - 0.7f) / 1.1f, 0.0f, 1.0f));
            if (r < 4.5f)
                over(120.0f / 255.0f, 250.0f / 255.0f, 1.0f, std::clamp((4.2f - r) / 1.4f, 0.0f, 1.0f));

            const std::size_t idx = (static_cast<std::size_t>(y) * W + static_cast<std::size_t>(x)) * 4u;
            rgba[idx + 0] = static_cast<std::uint8_t>(std::clamp(out_r * 255.0f, 0.0f, 255.0f));
            rgba[idx + 1] = static_cast<std::uint8_t>(std::clamp(out_g * 255.0f, 0.0f, 255.0f));
            rgba[idx + 2] = static_cast<std::uint8_t>(std::clamp(out_b * 255.0f, 0.0f, 255.0f));
            rgba[idx + 3] = static_cast<std::uint8_t>(std::clamp(out_a * 255.0f, 0.0f, 255.0f));
        }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{rgba, W * 4u, 0};
    if (SUCCEEDED(dev_->CreateTexture2D(&td, &init, &reticle_tex_)) && reticle_tex_)
        (void)dev_->CreateShaderResourceView(reticle_tex_.Get(), nullptr, &reticle_srv_);
}

void SpatialUiRenderer::BuildFallbackCursorTexture() noexcept {
    if (!dev_)
        return;
    constexpr int W = 32;
    constexpr int H = 32;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W;
    bmi.bmiHeader.biHeight = -H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp)
            DeleteObject(bmp);
        if (dc)
            DeleteDC(dc);
        return;
    }
    HGDIOBJ old_b = SelectObject(dc, bmp);
    std::memset(bits, 0, W * H * 4);

    POINT arrow[7] = {{2, 2}, {2, 24}, {8, 19}, {13, 28}, {16, 26}, {11, 17}, {19, 17}};
    HBRUSH fill_br = CreateSolidBrush(RGB(255, 246, 210));
    HPEN out_pen = CreatePen(PS_SOLID, 2, RGB(28, 32, 46));
    HGDIOBJ ob = SelectObject(dc, fill_br);
    HGDIOBJ op = SelectObject(dc, out_pen);
    Polygon(dc, arrow, 7);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(fill_br);
    DeleteObject(out_pen);

    std::vector<std::uint8_t> rgba(W * H * 4, 0);
    const auto* src = static_cast<const std::uint8_t*>(bits);
    for (int i = 0; i < W * H; ++i) {
        const std::uint8_t b = src[i * 4 + 0];
        const std::uint8_t g = src[i * 4 + 1];
        const std::uint8_t r = src[i * 4 + 2];
        if (r != 0 || g != 0 || b != 0) {
            rgba[i * 4 + 0] = r;
            rgba[i * 4 + 1] = g;
            rgba[i * 4 + 2] = b;
            rgba[i * 4 + 3] = 255;
        }
    }

    SelectObject(dc, old_b);
    DeleteObject(bmp);
    DeleteDC(dc);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{rgba.data(), W * 4u, 0};
    cursor_tex_.Reset();
    cursor_srv_.Reset();
    if (SUCCEEDED(dev_->CreateTexture2D(&td, &init, &cursor_tex_)) && cursor_tex_) {
        (void)dev_->CreateShaderResourceView(cursor_tex_.Get(), nullptr, &cursor_srv_);
        cursor_w_ = W;
        cursor_h_ = H;
        cursor_hot_x_ = 2;
        cursor_hot_y_ = 2;
    }
}

void SpatialUiRenderer::UpdateNativeCursorTexture() noexcept {
    if (!dev_)
        return;

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || !ci.hCursor) {
        if (!cursor_srv_)
            BuildFallbackCursorTexture();
        return;
    }
    if (ci.hCursor == cached_hcursor_ && cursor_srv_)
        return;

    ICONINFO ii{};
    if (!GetIconInfo(ci.hCursor, &ii)) {
        if (!cursor_srv_)
            BuildFallbackCursorTexture();
        return;
    }

    int w = GetSystemMetrics(SM_CXCURSOR);
    int h = GetSystemMetrics(SM_CYCURSOR);
    BITMAP bm{};
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bm), &bm) > 0 && bm.bmWidth > 0 && bm.bmHeight > 0) {
        w = bm.bmWidth;
        h = bm.bmHeight;
    } else if (ii.hbmMask && GetObjectW(ii.hbmMask, sizeof(bm), &bm) > 0 && bm.bmWidth > 0 && bm.bmHeight > 0) {
        w = bm.bmWidth;
        h = ii.hbmColor ? bm.bmHeight : std::max(1, static_cast<int>(bm.bmHeight / 2));
    }
    w = std::clamp(w, 16, 128);
    h = std::clamp(h, 16, 128);
    const int hot_x = std::clamp(static_cast<int>(ii.xHotspot), 0, w - 1);
    const int hot_y = std::clamp(static_cast<int>(ii.yHotspot), 0, h - 1);
    if (ii.hbmColor)
        DeleteObject(ii.hbmColor);
    if (ii.hbmMask)
        DeleteObject(ii.hbmMask);

    auto render_cursor_on = [&](COLORREF bg, std::vector<std::uint8_t>& out_bgra) -> bool {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            if (dib)
                DeleteObject(dib);
            if (dc)
                DeleteDC(dc);
            return false;
        }
        HGDIOBJ old_b = SelectObject(dc, dib);
        HBRUSH br = CreateSolidBrush(bg);
        RECT rc{0, 0, w, h};
        FillRect(dc, &rc, br);
        DeleteObject(br);
        const BOOL ok = DrawIconEx(dc, 0, 0, ci.hCursor, w, h, 0, nullptr, DI_NORMAL);
        out_bgra.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
        std::memcpy(out_bgra.data(), bits, out_bgra.size());
        SelectObject(dc, old_b);
        DeleteObject(dib);
        DeleteDC(dc);
        return ok != FALSE;
    };

    std::vector<std::uint8_t> on_blk, on_wht;
    if (!render_cursor_on(RGB(0, 0, 0), on_blk) || !render_cursor_on(RGB(255, 255, 255), on_wht)) {
        if (!cursor_srv_)
            BuildFallbackCursorTexture();
        return;
    }

    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0);
    bool any_visible = false;
    for (int i = 0; i < w * h; ++i) {
        const int br = on_blk[i * 4 + 2], bg = on_blk[i * 4 + 1], bb = on_blk[i * 4 + 0];
        const int wr = on_wht[i * 4 + 2], wg = on_wht[i * 4 + 1], wb = on_wht[i * 4 + 0];
        const int da_r = std::clamp(255 - (wr - br), 0, 255);
        const int da_g = std::clamp(255 - (wg - bg), 0, 255);
        const int da_b = std::clamp(255 - (wb - bb), 0, 255);
        const int a = std::max({da_r, da_g, da_b});
        if (a > 2)
            any_visible = true;
        rgba[i * 4 + 0] = static_cast<std::uint8_t>(std::clamp(br, 0, a));
        rgba[i * 4 + 1] = static_cast<std::uint8_t>(std::clamp(bg, 0, a));
        rgba[i * 4 + 2] = static_cast<std::uint8_t>(std::clamp(bb, 0, a));
        rgba[i * 4 + 3] = static_cast<std::uint8_t>(a);
    }

    if (!any_visible) {
        if (!cursor_srv_)
            BuildFallbackCursorTexture();
        return;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(w);
    td.Height = static_cast<UINT>(h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{rgba.data(), static_cast<UINT>(w * 4), 0};

    ComPtr<ID3D11Texture2D> new_tex;
    ComPtr<ID3D11ShaderResourceView> new_srv;
    if (SUCCEEDED(dev_->CreateTexture2D(&td, &init, &new_tex)) && new_tex &&
        SUCCEEDED(dev_->CreateShaderResourceView(new_tex.Get(), nullptr, &new_srv)) && new_srv) {
        cursor_tex_ = new_tex;
        cursor_srv_ = new_srv;
        cached_hcursor_ = ci.hCursor;
        cursor_w_ = static_cast<std::uint32_t>(w);
        cursor_h_ = static_cast<std::uint32_t>(h);
        cursor_hot_x_ = hot_x;
        cursor_hot_y_ = hot_y;
    }
}

void SpatialUiRenderer::ReleaseNativeCursor() noexcept {
    cursor_srv_.Reset();
    cursor_tex_.Reset();
    reticle_srv_.Reset();
    reticle_tex_.Reset();
    cached_hcursor_ = nullptr;
    cursor_active_ = false;
}

bool SpatialUiRenderer::InitRenderer(ID3D11Device* dev) noexcept {
    if (!dev)
        return false;
    ComPtr<ID3DBlob> vsb, psb, err;
    if (FAILED(D3DCompile(kCtrlHlsl, sizeof(kCtrlHlsl) - 1, nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0,
                          &vsb, &err)) ||
        FAILED(D3DCompile(kCtrlHlsl, sizeof(kCtrlHlsl) - 1, nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0,
                          &psb, &err))) {
        return false;
    }
    if (FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &ctrl_vs_)) ||
        FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ctrl_ps_))) {
        return false;
    }
    D3D11_INPUT_ELEMENT_DESC ied[4] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(dev->CreateInputLayout(ied, 4, vsb->GetBufferPointer(), vsb->GetBufferSize(), &ctrl_il_)))
        return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(CtrlCbData);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&cbd, nullptr, &ctrl_cb_)))
        return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 16;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&sd, &ctrl_sampler_)))
        return false;

    for (int h = 0; h < 2; ++h) {
        const bool is_right = (h == 1);
        const std::wstring base_name =
            is_right ? L"oculus_quest_plus_controller_right" : L"oculus_quest_plus_controller_left";
        std::vector<CtrlVertex> verts;
        const auto model_dir = FindQuest3ModelDir(is_right);
        if (!model_dir.empty() && LoadQuest3TouchPlusObjToAimSpace(model_dir / (base_name + L".obj"), is_right, verts)) {
            ctrl_mesh_[h].has_texture =
                LoadPngToD3d11Texture(dev, model_dir / (base_name + L"_color.png"),
                                      ctrl_mesh_[h].tex, ctrl_mesh_[h].srv);
        } else {
            ctrl_mesh_[h].has_texture = false;
            BuildQuest3FallbackMeshAimSpace(verts, is_right);
        }
        ctrl_mesh_[h].vertex_count = static_cast<std::uint32_t>(verts.size());
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(CtrlVertex));
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vinit{verts.data(), 0, 0};
        if (FAILED(dev->CreateBuffer(&vbd, &vinit, &ctrl_mesh_[h].vb)))
            return false;
    }

    D3D11_BUFFER_DESC rvbd{};
    rvbd.ByteWidth = static_cast<UINT>(256 * sizeof(CtrlVertex));
    rvbd.Usage = D3D11_USAGE_DYNAMIC;
    rvbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    rvbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&rvbd, nullptr, &ray_vb_)))
        return false;

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(dev->CreateBlendState(&bd, &ctrl_blend_)))
        return false;

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.DepthClipEnable = TRUE;
    if (FAILED(dev->CreateRasterizerState(&rsd, &ctrl_rs_)))
        return false;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    dsd.StencilEnable = FALSE;
    if (FAILED(dev->CreateDepthStencilState(&dsd, &ctrl_ds_)))
        return false;

    D3D11_DEPTH_STENCIL_DESC dsd_ro = dsd;
    dsd_ro.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(dev->CreateDepthStencilState(&dsd_ro, &ctrl_ds_readonly_)))
        return false;

    renderer_ready_ = true;
    return true;
}

bool SpatialUiRenderer::EnsureDepthBuffer(std::uint32_t w, std::uint32_t h) noexcept {
    if (!dev_ || w == 0 || h == 0)
        return false;
    if (depth_dsv_ && depth_w_ == w && depth_h_ == h)
        return true;
    depth_dsv_.Reset();
    depth_tex_.Reset();
    depth_w_ = 0;
    depth_h_ = 0;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &depth_tex_)) || !depth_tex_)
        return false;
    if (FAILED(dev_->CreateDepthStencilView(depth_tex_.Get(), nullptr, &depth_dsv_)) || !depth_dsv_) {
        depth_tex_.Reset();
        return false;
    }
    depth_w_ = w;
    depth_h_ = h;
    return true;
}

void SpatialUiRenderer::ReleaseRenderer() noexcept {
    ctrl_vs_.Reset();
    ctrl_ps_.Reset();
    ctrl_il_.Reset();
    ctrl_cb_.Reset();
    for (int h = 0; h < 2; ++h) {
        ctrl_mesh_[h].vb.Reset();
        ctrl_mesh_[h].tex.Reset();
        ctrl_mesh_[h].srv.Reset();
        ctrl_mesh_[h].vertex_count = 0;
        ctrl_mesh_[h].has_texture = false;
    }
    ray_vb_.Reset();
    ctrl_sampler_.Reset();
    ctrl_blend_.Reset();
    ctrl_rs_.Reset();
    ctrl_ds_.Reset();
    ctrl_ds_readonly_.Reset();
    depth_dsv_.Reset();
    depth_tex_.Reset();
    depth_w_ = 0;
    depth_h_ = 0;
    renderer_ready_ = false;
}

bool SpatialUiRenderer::Initialize(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    Shutdown();
    dev_ = dev;
    ctx_ = ctx;
    if (!dev || !ctx)
        return false;

    const bool d2d_ok = InitD2dFactories();
    const bool ok = d2d_ok &&
                    CreateD2dPanelTexture(wrist_panel_[0], 480, 160) &&
                    CreateD2dPanelTexture(wrist_panel_[1], 480, 160) &&
                    CreateD2dPanelTexture(shared_ui_panel_, 1280, 760) &&
                    CreateD2dPanelTexture(overlay_panel_, 960, 320);
    const bool r_ok = InitRenderer(dev);
    BuildFallbackCursorTexture();
    BuildReticleTexture();
    initialized_ = ok && r_ok;
    return initialized_;
}

void SpatialUiRenderer::Shutdown() noexcept {
    DestroyD2dPanelTexture(wrist_panel_[0]);
    DestroyD2dPanelTexture(wrist_panel_[1]);
    DestroyD2dPanelTexture(shared_ui_panel_);
    DestroyD2dPanelTexture(overlay_panel_);
    ReleaseD2dFactories();
    ReleaseNativeCursor();
    ReleaseRenderer();
    dev_ = nullptr;
    ctx_ = nullptr;
    initialized_ = false;
}

void SpatialUiRenderer::RenderPanelD2d(D2dPanelTexture& p, const UiPanelViewModel& vm) noexcept {
    if (!p.initialized || !ctx_ || !p.tex || !p.srv || !p.rt || !p.wic_bmp)
        return;

    std::uint64_t h = 14695981039346656037ull;
    h = Fnv1aUpdate(h, &vm.kind, sizeof(vm.kind));
    h = Fnv1aStr(h, vm.title);
    h = Fnv1aStr(h, vm.subtitle);
    h = Fnv1aUpdate(h, &vm.hovered_id, sizeof(vm.hovered_id));
    h = Fnv1aUpdate(h, &vm.pressed_id, sizeof(vm.pressed_id));
    for (const auto& w : vm.widgets) {
        h = Fnv1aUpdate(h, &w.id, sizeof(w.id));
        h = Fnv1aUpdate(h, &w.kind, sizeof(w.kind));
        h = Fnv1aUpdate(h, &w.icon, sizeof(w.icon));
        h = Fnv1aUpdate(h, &w.active, sizeof(w.active));
        h = Fnv1aUpdate(h, &w.accent, sizeof(w.accent));
        h = Fnv1aUpdate(h, &w.disabled, sizeof(w.disabled));
        const int st_q = static_cast<int>(std::lround(w.slider_t * 1000.0f));
        h = Fnv1aUpdate(h, &st_q, sizeof(st_q));
        h = Fnv1aStr(h, w.label);
        h = Fnv1aStr(h, w.sublabel);
        h = Fnv1aStr(h, w.value_text);
    }
    if (h == p.last_hash)
        return;

    const float W = static_cast<float>(p.width);
    const float H = static_cast<float>(p.height);
    ID2D1RenderTarget* rt = p.rt.Get();

    ComPtr<ID2D1SolidColorBrush> br;
    if (FAILED(rt->CreateSolidColorBrush(Rgba(255, 255, 255, 1.0f), &br)) || !br)
        return;

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    if (vm.kind == UiPanelKind::WristStrip) {
        // Transparent background — 3 standalone circular frosted/glowing icon-only buttons!
        for (const auto& w : vm.widgets) {
            const float cx = 0.5f * (w.x0 + w.x1) * W;
            const float cy = 0.5f * (w.y0 + w.y1) * H;
            const float rad = std::min((w.x1 - w.x0) * W, (w.y1 - w.y0) * H) * 0.48f;
            const bool hov = (!w.disabled && w.id == vm.hovered_id);

            // Subtle outer shadow ring
            br->SetColor(Rgba(4, 8, 16, w.disabled ? 0.35f : 0.62f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 3.0f), rad + 3.0f, rad + 3.0f), br.Get());

            // Circle body fill
            if (w.disabled)
                br->SetColor(Rgba(22, 26, 36, 0.52f));
            else if (hov && w.active)
                br->SetColor(Rgba(34, 152, 214, 0.94f));
            else if (hov)
                br->SetColor(Rgba(46, 114, 166, 0.92f));
            else if (w.active)
                br->SetColor(Rgba(20, 118, 178, 0.90f));
            else
                br->SetColor(Rgba(18, 26, 40, 0.86f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), br.Get());

            // Crisp glowing rim
            if (w.disabled)
                br->SetColor(Rgba(82, 92, 110, 0.45f));
            else if (hov)
                br->SetColor(Rgba(185, 250, 255, 1.0f));
            else if (w.active)
                br->SetColor(Rgba(112, 234, 255, 0.96f));
            else
                br->SetColor(Rgba(96, 146, 186, 0.72f));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), br.Get(),
                            hov ? 4.2f : (w.active ? 3.4f : 2.2f));

            // Vector icon centered inside circle
            if (w.disabled)
                br->SetColor(Rgba(110, 120, 138, 0.62f));
            else if (w.active || hov)
                br->SetColor(Rgba(255, 255, 255, 1.0f));
            else
                br->SetColor(Rgba(214, 232, 248, 0.94f));
            DrawVectorIcon(rt, d2d_factory_.Get(), br.Get(), w.icon, cx, cy, rad * 0.56f);
        }
    } else if (vm.kind == UiPanelKind::RecenterPrompt) {
        // Centered translucent prompt card with glowing cyan rim and horizon crosshair
        const D2D1_ROUNDED_RECT bg{D2D1::RectF(12.0f, 12.0f, W - 12.0f, H - 12.0f), 26.0f, 26.0f};
        br->SetColor(Rgba(11, 18, 30, 0.90f));
        rt->FillRoundedRectangle(bg, br.Get());
        br->SetColor(Rgba(88, 218, 255, 0.88f));
        rt->DrawRoundedRectangle(bg, br.Get(), 3.0f);

        // Horizon line + center crosshair icon
        br->SetColor(Rgba(88, 218, 255, 0.25f));
        rt->DrawLine(D2D1::Point2F(60.0f, 92.0f), D2D1::Point2F(W - 60.0f, 92.0f), br.Get(), 2.0f);
        br->SetColor(Rgba(116, 236, 255, 0.96f));
        DrawVectorIcon(rt, d2d_factory_.Get(), br.Get(), UiIconKind::RecenterCrosshair, W * 0.5f, 92.0f, 34.0f);

        if (tf_overlay_title_ && !vm.title.empty()) {
            br->SetColor(Rgba(240, 250, 255, 1.0f));
            rt->DrawTextW(vm.title.c_str(), static_cast<UINT32>(vm.title.size()), tf_overlay_title_.Get(),
                          D2D1::RectF(40.0f, 146.0f, W - 40.0f, 204.0f), br.Get());
        }
        if (tf_overlay_sub_ && !vm.subtitle.empty()) {
            br->SetColor(Rgba(175, 220, 244, 0.96f));
            rt->DrawTextW(vm.subtitle.c_str(), static_cast<UINT32>(vm.subtitle.size()), tf_overlay_sub_.Get(),
                          D2D1::RectF(44.0f, 206.0f, W - 44.0f, H - 24.0f), br.Get());
        }
    } else if (vm.kind == UiPanelKind::ToastPill) {
        // Sleek floating HUD toast pill (bottom half of 960x320 canvas centered cleanly)
        const float ph = 112.0f;
        const float py = (H - ph) * 0.5f;
        const D2D1_ROUNDED_RECT pill{D2D1::RectF(36.0f, py, W - 36.0f, py + ph), ph * 0.5f, ph * 0.5f};
        br->SetColor(Rgba(12, 22, 38, 0.92f));
        rt->FillRoundedRectangle(pill, br.Get());
        br->SetColor(Rgba(92, 224, 255, 0.90f));
        rt->DrawRoundedRectangle(pill, br.Get(), 3.0f);
        if (tf_overlay_title_ && !vm.title.empty()) {
            br->SetColor(Rgba(244, 252, 255, 1.0f));
            rt->DrawTextW(vm.title.c_str(), static_cast<UINT32>(vm.title.size()), tf_overlay_title_.Get(),
                          D2D1::RectF(64.0f, py, W - 64.0f, py + ph), br.Get());
        }
    } else if (vm.kind == UiPanelKind::SettingsPanel) {
        // Modern frosted cosmic dark-navy window
        const D2D1_ROUNDED_RECT outer{D2D1::RectF(6.0f, 6.0f, W - 6.0f, H - 6.0f), 22.0f, 22.0f};
        br->SetColor(Rgba(12, 17, 28, 0.94f));
        rt->FillRoundedRectangle(outer, br.Get());
        br->SetColor(Rgba(68, 168, 224, 0.62f));
        rt->DrawRoundedRectangle(outer, br.Get(), 2.2f);

        // Left sidebar subtle tint
        const D2D1_ROUNDED_RECT side_bg{D2D1::RectF(14.0f, 88.0f, 286.0f, H - 16.0f), 16.0f, 16.0f};
        br->SetColor(Rgba(17, 24, 38, 0.85f));
        rt->FillRoundedRectangle(side_bg, br.Get());

        // Top header separator hairline
        br->SetColor(Rgba(78, 134, 178, 0.30f));
        rt->DrawLine(D2D1::Point2F(22.0f, 80.0f), D2D1::Point2F(W - 22.0f, 80.0f), br.Get(), 1.5f);

        // App Title in top-left header
        if (tf_title_ && !vm.title.empty()) {
            br->SetColor(Rgba(110, 232, 255, 1.0f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(38.0f, 44.0f), 7.0f, 7.0f), br.Get());
            br->SetColor(Rgba(238, 248, 255, 1.0f));
            rt->DrawTextW(vm.title.c_str(), static_cast<UINT32>(vm.title.size()), tf_title_.Get(),
                          D2D1::RectF(56.0f, 16.0f, 290.0f, 72.0f), br.Get());
        }

        // Pass 1: Section Cards (background containers drawn first)
        for (const auto& w : vm.widgets) {
            if (w.kind != UiWidgetKind::SectionCard)
                continue;
            const D2D1_RECT_F r = D2D1::RectF(w.x0 * W, w.y0 * H, w.x1 * W, w.y1 * H);
            const D2D1_ROUNDED_RECT rr{r, 14.0f, 14.0f};
            br->SetColor(Rgba(20, 28, 44, 0.90f));
            rt->FillRoundedRectangle(rr, br.Get());
            br->SetColor(Rgba(68, 108, 146, 0.38f));
            rt->DrawRoundedRectangle(rr, br.Get(), 1.4f);

            if (tf_section_ && !w.label.empty()) {
                br->SetColor(Rgba(232, 244, 255, 1.0f));
                rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_section_.Get(),
                              D2D1::RectF(r.left + 20.0f, r.top + 14.0f, r.right - 20.0f, r.top + 44.0f), br.Get());
            }
            if (tf_small_ && !w.sublabel.empty()) {
                br->SetColor(Rgba(150, 184, 212, 0.92f));
                rt->DrawTextW(w.sublabel.c_str(), static_cast<UINT32>(w.sublabel.size()), tf_small_.Get(),
                              D2D1::RectF(r.left + 20.0f, r.top + 45.0f, r.right - 20.0f, r.bottom - 10.0f), br.Get());
            }
        }

        // Pass 2: Interactive & Foreground Widgets
        for (const auto& w : vm.widgets) {
            if (w.kind == UiWidgetKind::SectionCard)
                continue;
            const D2D1_RECT_F r = D2D1::RectF(w.x0 * W, w.y0 * H, w.x1 * W, w.y1 * H);
            const bool hov = (!w.disabled && w.id != 0 && w.id == vm.hovered_id);
            const bool prs = (!w.disabled && w.id != 0 && w.id == vm.pressed_id);

            switch (w.kind) {
            case UiWidgetKind::StatusPill: {
                const float rad = (r.bottom - r.top) * 0.5f;
                const D2D1_ROUNDED_RECT pill{r, rad, rad};
                if (w.accent)
                    br->SetColor(Rgba(118, 76, 26, 0.85f));
                else if (w.active)
                    br->SetColor(Rgba(18, 94, 134, 0.88f));
                else
                    br->SetColor(Rgba(26, 36, 54, 0.88f));
                rt->FillRoundedRectangle(pill, br.Get());
                br->SetColor(w.accent ? Rgba(255, 194, 96, 0.82f)
                                      : (w.active ? Rgba(92, 224, 255, 0.80f) : Rgba(74, 108, 142, 0.50f)));
                rt->DrawRoundedRectangle(pill, br.Get(), 1.4f);
                if (tf_small_center_) {
                    br->SetColor(Rgba(236, 246, 255, 0.98f));
                    rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_small_center_.Get(), r,
                                  br.Get());
                }
                break;
            }
            case UiWidgetKind::NavTab: {
                const D2D1_ROUNDED_RECT rr{r, 12.0f, 12.0f};
                if (w.active)
                    br->SetColor(Rgba(22, 106, 158, 0.92f));
                else if (hov)
                    br->SetColor(Rgba(34, 58, 86, 0.90f));
                else
                    br->SetColor(Rgba(22, 32, 48, 0.55f));
                rt->FillRoundedRectangle(rr, br.Get());
                if (w.active || hov) {
                    br->SetColor(w.active ? Rgba(106, 232, 255, 0.92f) : Rgba(116, 178, 220, 0.65f));
                    rt->DrawRoundedRectangle(rr, br.Get(), w.active ? 2.0f : 1.4f);
                }
                if (w.active) {
                    br->SetColor(Rgba(110, 238, 255, 1.0f));
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(r.left + 4.0f, r.top + 14.0f, r.left + 9.0f, r.bottom - 14.0f),
                                          2.5f, 2.5f),
                        br.Get());
                }
                const float icx = r.left + 32.0f;
                const float icy = 0.5f * (r.top + r.bottom);
                br->SetColor(w.active ? Rgba(255, 255, 255, 1.0f) : Rgba(168, 206, 234, 0.92f));
                DrawVectorIcon(rt, d2d_factory_.Get(), br.Get(), w.icon, icx, icy, 15.0f);
                if (tf_body_) {
                    br->SetColor(w.active ? Rgba(255, 255, 255, 1.0f) : Rgba(206, 224, 240, 0.94f));
                    rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_body_.Get(),
                                  D2D1::RectF(r.left + 58.0f, r.top, r.right - 10.0f, r.bottom), br.Get());
                }
                break;
            }
            case UiWidgetKind::ToggleSwitch: {
                const D2D1_ROUNDED_RECT rr{r, 11.0f, 11.0f};
                br->SetColor(hov ? Rgba(34, 52, 78, 0.92f) : Rgba(25, 36, 54, 0.78f));
                rt->FillRoundedRectangle(rr, br.Get());
                br->SetColor(hov ? Rgba(122, 226, 255, 0.88f)
                                 : (w.active ? Rgba(64, 178, 224, 0.55f) : Rgba(68, 96, 128, 0.42f)));
                rt->DrawRoundedRectangle(rr, br.Get(), hov ? 2.0f : 1.3f);

                // Text on left
                const float sw_w = 64.0f;
                const float sw_h = 30.0f;
                const float text_r = r.right - sw_w - 26.0f;
                if (w.sublabel.empty()) {
                    if (tf_body_) {
                        br->SetColor(Rgba(234, 245, 255, 1.0f));
                        rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_body_.Get(),
                                      D2D1::RectF(r.left + 16.0f, r.top, text_r, r.bottom), br.Get());
                    }
                } else {
                    if (tf_body_) {
                        br->SetColor(Rgba(236, 246, 255, 1.0f));
                        rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_body_.Get(),
                                      D2D1::RectF(r.left + 16.0f, r.top + 6.0f, text_r, r.top + 34.0f), br.Get());
                    }
                    if (tf_small_) {
                        br->SetColor(Rgba(148, 182, 210, 0.92f));
                        rt->DrawTextW(w.sublabel.c_str(), static_cast<UINT32>(w.sublabel.size()), tf_small_.Get(),
                                      D2D1::RectF(r.left + 16.0f, r.top + 35.0f, text_r, r.bottom - 4.0f), br.Get());
                    }
                }

                // True pill toggle switch on right
                const float sx1 = r.right - 16.0f;
                const float sx0 = sx1 - sw_w;
                const float sy = 0.5f * (r.top + r.bottom);
                const D2D1_ROUNDED_RECT pill{D2D1::RectF(sx0, sy - sw_h * 0.5f, sx1, sy + sw_h * 0.5f),
                                             sw_h * 0.5f, sw_h * 0.5f};
                br->SetColor(w.active ? Rgba(34, 174, 228, 1.0f) : Rgba(56, 70, 92, 1.0f));
                rt->FillRoundedRectangle(pill, br.Get());
                const float knob_x = w.active ? (sx1 - sw_h * 0.5f) : (sx0 + sw_h * 0.5f);
                br->SetColor(Rgba(255, 255, 255, 1.0f));
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, sy), sw_h * 0.36f, sw_h * 0.36f), br.Get());
                break;
            }
            case UiWidgetKind::SegmentItem:
            case UiWidgetKind::Button: {
                const float rad = (w.kind == UiWidgetKind::SegmentItem) ? 9.0f : 11.0f;
                const D2D1_ROUNDED_RECT rr{r, rad, rad};
                if (w.disabled)
                    br->SetColor(Rgba(24, 30, 42, 0.60f));
                else if (w.accent)
                    br->SetColor(hov ? Rgba(214, 126, 38, 0.96f) : Rgba(168, 92, 28, 0.92f));
                else if (w.active)
                    br->SetColor(hov ? Rgba(36, 150, 206, 0.96f) : Rgba(22, 118, 174, 0.94f));
                else if (hov)
                    br->SetColor(Rgba(44, 84, 122, 0.94f));
                else
                    br->SetColor(Rgba(28, 40, 60, 0.88f));
                rt->FillRoundedRectangle(rr, br.Get());

                if (w.disabled)
                    br->SetColor(Rgba(62, 72, 90, 0.45f));
                else if (hov)
                    br->SetColor(Rgba(175, 245, 255, 0.98f));
                else if (w.accent)
                    br->SetColor(Rgba(255, 198, 108, 0.90f));
                else if (w.active)
                    br->SetColor(Rgba(104, 232, 255, 0.94f));
                else
                    br->SetColor(Rgba(74, 114, 150, 0.55f));
                rt->DrawRoundedRectangle(rr, br.Get(), (hov || w.active) ? 2.0f : 1.3f);

                if (tf_body_center_) {
                    br->SetColor(w.disabled ? Rgba(110, 120, 138, 0.72f)
                                            : ((w.active || hov || w.accent) ? Rgba(255, 255, 255, 1.0f)
                                                                             : Rgba(218, 234, 248, 0.96f)));
                    rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_body_center_.Get(),
                                  D2D1::RectF(r.left + 6.0f, r.top, r.right - 6.0f, r.bottom), br.Get());
                }
                break;
            }
            case UiWidgetKind::Slider: {
                const D2D1_ROUNDED_RECT rr{r, 11.0f, 11.0f};
                br->SetColor((hov || prs) ? Rgba(32, 48, 72, 0.92f) : Rgba(24, 34, 52, 0.76f));
                rt->FillRoundedRectangle(rr, br.Get());
                br->SetColor((hov || prs) ? Rgba(116, 224, 255, 0.85f) : Rgba(68, 98, 130, 0.40f));
                rt->DrawRoundedRectangle(rr, br.Get(), (hov || prs) ? 1.8f : 1.2f);

                const float cy = 0.5f * (r.top + r.bottom);
                const float track_x0 = w.label.empty() ? (r.left + 18.0f) : (r.left + (r.right - r.left) * 0.34f);
                const float track_x1 = r.right - 165.0f;

                if (tf_body_ && !w.label.empty()) {
                    br->SetColor(Rgba(228, 240, 252, 0.98f));
                    rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_body_.Get(),
                                  D2D1::RectF(r.left + 16.0f, r.top, track_x0 - 12.0f, r.bottom), br.Get());
                }

                // Track background
                const float th = 10.0f;
                const D2D1_ROUNDED_RECT tr_bg{D2D1::RectF(track_x0, cy - th * 0.5f, track_x1, cy + th * 0.5f),
                                              th * 0.5f, th * 0.5f};
                br->SetColor(Rgba(44, 58, 80, 1.0f));
                rt->FillRoundedRectangle(tr_bg, br.Get());

                // Filled track portion
                const float tx = track_x0 + std::clamp(w.slider_t, 0.0f, 1.0f) * std::max(1.0f, track_x1 - track_x0);
                const D2D1_ROUNDED_RECT tr_fg{D2D1::RectF(track_x0, cy - th * 0.5f, tx, cy + th * 0.5f),
                                              th * 0.5f, th * 0.5f};
                br->SetColor(Rgba(46, 198, 248, 1.0f));
                rt->FillRoundedRectangle(tr_fg, br.Get());

                // Thumb knob
                const float kr = (hov || prs) ? 13.5f : 11.5f;
                br->SetColor(Rgba(255, 255, 255, 1.0f));
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, cy), kr, kr), br.Get());
                br->SetColor(Rgba(46, 198, 248, 1.0f));
                rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(tx, cy), kr, kr), br.Get(), 2.5f);

                // Value text on right
                if (tf_value_ && !w.value_text.empty()) {
                    br->SetColor(Rgba(142, 236, 255, 1.0f));
                    rt->DrawTextW(w.value_text.c_str(), static_cast<UINT32>(w.value_text.size()), tf_value_.Get(),
                                  D2D1::RectF(track_x1 + 10.0f, r.top, r.right - 16.0f, r.bottom), br.Get());
                }
                break;
            }
            case UiWidgetKind::Label: {
                if (!w.label.empty() && tf_body_) {
                    br->SetColor(Rgba(214, 232, 248, 0.96f));
                    const D2D1_RECT_F lr = w.sublabel.empty()
                                               ? r
                                               : D2D1::RectF(r.left, r.top, r.right, r.top + 30.0f);
                    rt->DrawTextW(w.label.c_str(), static_cast<UINT32>(w.label.size()), tf_body_.Get(), lr, br.Get());
                }
                if (!w.sublabel.empty() && tf_small_) {
                    br->SetColor(Rgba(146, 178, 206, 0.92f));
                    const D2D1_RECT_F sr = w.label.empty()
                                               ? r
                                               : D2D1::RectF(r.left, r.top + 30.0f, r.right, r.bottom);
                    rt->DrawTextW(w.sublabel.c_str(), static_cast<UINT32>(w.sublabel.size()), tf_small_.Get(), sr,
                                  br.Get());
                }
                break;
            }
            default:
                break;
            }
        }
    }

    if (FAILED(rt->EndDraw()))
        return;

    const UINT stride = p.width * 4u;
    if (SUCCEEDED(p.wic_bmp->CopyPixels(nullptr, stride, static_cast<UINT>(p.bgra_scratch.size()),
                                        p.bgra_scratch.data()))) {
        ctx_->UpdateSubresource(p.tex.Get(), 0, nullptr, p.bgra_scratch.data(), stride, 0);
        ctx_->GenerateMips(p.srv.Get());
        p.last_hash = h;
    }
}

void SpatialUiRenderer::PrepareFrame(const SpatialFrameOutput& frame, const SpatialRenderHudInput& hud) noexcept {
    if (!initialized_)
        return;

    for (int h = 0; h < 2; ++h) {
        if (frame.wrist_vm[h].visible)
            RenderPanelD2d(wrist_panel_[h], frame.wrist_vm[h]);
    }
    if (frame.shared_panel_vm.visible)
        RenderPanelD2d(shared_ui_panel_, frame.shared_panel_vm);
    if (frame.overlay_vm.visible)
        RenderPanelD2d(overlay_panel_, frame.overlay_vm);

    cursor_active_ = false;
    cursor_inv_w_ = 0.0f;
    cursor_inv_h_ = 0.0f;
    if (frame.near_mouse_active && hud.ready) {
        if (hud.game_foreground) {
            UpdateNativeCursorTexture();
        } else if (cached_hcursor_ != nullptr || !cursor_srv_) {
            // Game is unfocused: never sample an unrelated foreground desktop window's cursor (e.g. Notepad I-beam).
            cached_hcursor_ = nullptr;
            BuildFallbackCursorTexture();
        }
        if (cursor_srv_) {
            const float hud_px_w = std::max(640.0f, static_cast<float>(hud.hud_px_w));
            const float hud_px_h = std::max(360.0f, static_cast<float>(hud.hud_px_h));
            const float scale_px = std::clamp(hud_px_h / 1080.0f, 1.0f, 2.0f);
            const float cw_uv = (static_cast<float>(cursor_w_) * scale_px) / hud_px_w;
            const float ch_uv = (static_cast<float>(cursor_h_) * scale_px) / hud_px_h;
            const float hot_u = (static_cast<float>(cursor_hot_x_) * scale_px) / hud_px_w;
            const float hot_v = (static_cast<float>(cursor_hot_y_) * scale_px) / hud_px_h;
            cursor_u0_ = frame.mouse_u - hot_u;
            cursor_v0_ = frame.mouse_v - hot_v;
            cursor_inv_w_ = (cw_uv > 1e-5f) ? (1.0f / cw_uv) : 0.0f;
            cursor_inv_h_ = (ch_uv > 1e-5f) ? (1.0f / ch_uv) : 0.0f;
            cursor_active_ = (cursor_inv_w_ > 0.0f && cursor_inv_h_ > 0.0f);
        }
    }
}

void SpatialUiRenderer::DrawSpatialQuad(ID3D11DeviceContext* ctx, const ColMajorMat4& vp,
                                        const XrPoseData& pose, float width_m, float height_m,
                                        ID3D11ShaderResourceView* srv, bool srgb_to_linear, bool flip_y,
                                        bool key_black_bg, float u0, float v0, float u1, float v1,
                                        ID3D11ShaderResourceView* cursor_srv, float cur_u0, float cur_v0,
                                        float cur_inv_w, float cur_inv_h) noexcept {
    if (!ctx || !srv || width_m <= 1e-4f || height_m <= 1e-4f)
        return;
    const float hw = width_m * 0.5f;
    const float hh = height_m * 0.5f;
    const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    auto mk = [&](float x, float y, float u, float v) -> CtrlVertex {
        CtrlVertex cv{};
        cv.pos[0] = x; cv.pos[1] = y; cv.pos[2] = 0.0f;
        cv.norm[2] = 1.0f;
        cv.uv[0] = u; cv.uv[1] = v;
        std::memcpy(cv.col, white, sizeof(cv.col));
        return cv;
    };
    CtrlVertex qv[6] = {
        mk(-hw,  hh, 0.0f, 0.0f), mk( hw,  hh, 1.0f, 0.0f), mk( hw, -hh, 1.0f, 1.0f),
        mk(-hw,  hh, 0.0f, 0.0f), mk( hw, -hh, 1.0f, 1.0f), mk(-hw, -hh, 0.0f, 1.0f),
    };

    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(ray_vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        std::memcpy(m.pData, qv, sizeof(qv));
        ctx->Unmap(ray_vb_.Get(), 0);
    }

    const ColMajorMat4 model = BuildOpenXrModelMatrix(pose);
    const ColMajorMat4 mvp = MultiplyColMajorMat4(vp, model);
    if (SUCCEEDED(ctx->Map(ctrl_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        CtrlCbData d{};
        std::memcpy(d.mvp, mvp.m, sizeof(d.mvp));
        std::memcpy(d.model, model.m, sizeof(d.model));
        d.tint[0] = d.tint[1] = d.tint[2] = d.tint[3] = 1.0f;
        d.params[0] = 1.0f;
        d.params[3] = 2.0f;
        d.extra[0] = srgb_to_linear ? 1.0f : 0.0f;
        d.extra[1] = key_black_bg ? 1.0f : 0.0f;
        d.extra[2] = flip_y ? 1.0f : 0.0f;
        d.uv_rect[0] = u0;
        d.uv_rect[1] = v0;
        d.uv_rect[2] = u1;
        d.uv_rect[3] = v1;
        if (cursor_srv && cur_inv_w > 0.0f && cur_inv_h > 0.0f) {
            d.cursor_rect[0] = cur_u0;
            d.cursor_rect[1] = cur_v0;
            d.cursor_rect[2] = cur_inv_w;
            d.cursor_rect[3] = cur_inv_h;
        }
        std::memcpy(m.pData, &d, sizeof(d));
        ctx->Unmap(ctrl_cb_.Get(), 0);
    }

    const UINT stride = sizeof(CtrlVertex);
    const UINT offset = 0;
    ID3D11Buffer* vbs[1] = {ray_vb_.Get()};
    ID3D11ShaderResourceView* srvs[2] = {srv, cursor_srv};
    ctx->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->Draw(6, 0);
}

void SpatialUiRenderer::RenderEye(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* dst_rtv,
                                  std::uint32_t dst_w, std::uint32_t dst_h, bool dst_is_srgb,
                                  const XrPoseData& eye_pose, const XrFovData& eye_fov,
                                  const SpatialFrameOutput& frame, const SpatialRenderHudInput& hud) noexcept {
    if (!renderer_ready_ || !ctx || !dst_rtv || dst_w == 0 || dst_h == 0)
        return;

    const bool has_any_ctrl =
        (frame.hands[0].active && (frame.hands[0].aim_valid || frame.hands[0].grip_valid) &&
         ctrl_mesh_[0].vb && ctrl_mesh_[0].vertex_count > 0) ||
        (frame.hands[1].active && (frame.hands[1].aim_valid || frame.hands[1].grip_valid) &&
         ctrl_mesh_[1].vb && ctrl_mesh_[1].vertex_count > 0);
    const bool has_any_panel =
        (frame.panel_pose_valid &&
         ((frame.show_game_hud && hud.ready && hud.srv) ||
          (frame.shared_panel_vm.visible && shared_ui_panel_.srv))) ||
        (frame.wrist_vm[0].visible && wrist_panel_[0].srv) ||
        (frame.wrist_vm[1].visible && wrist_panel_[1].srv) ||
        (frame.overlay_vm.visible && overlay_panel_.srv);
    const bool has_any_ray = frame.rays[0].visible || frame.rays[1].visible;
    if (!has_any_ctrl && !has_any_panel && !has_any_ray)
        return;

    const bool has_depth = EnsureDepthBuffer(dst_w, dst_h);
    ID3D11DepthStencilView* active_dsv = has_depth ? depth_dsv_.Get() : nullptr;
    if (active_dsv)
        ctx->ClearDepthStencilView(active_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);

    const ColMajorMat4 proj = BuildOpenXrProjectionD3d11(eye_fov, 0.02f, 20.0f);
    const ColMajorMat4 view = BuildOpenXrViewMatrix(eye_pose);
    const ColMajorMat4 vp = MultiplyColMajorMat4(proj, view);
    const Vec3 eye_p{eye_pose.pos[0], eye_pose.pos[1], eye_pose.pos[2]};

    ID3D11RenderTargetView* rtvs[1] = {dst_rtv};
    D3D11_VIEWPORT vp_d3d{0.0f, 0.0f, static_cast<float>(dst_w), static_cast<float>(dst_h), 0.0f, 1.0f};
    ctx->OMSetRenderTargets(1, rtvs, active_dsv);
    ctx->RSSetViewports(1, &vp_d3d);
    ctx->RSSetState(ctrl_rs_.Get());
    const FLOAT bf[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(ctrl_blend_.Get(), bf, 0xFFFFFFFFu);
    ctx->IASetInputLayout(ctrl_il_.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(ctrl_vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ctrl_ps_.Get(), nullptr, 0);
    ID3D11Buffer* cbs[1] = {ctrl_cb_.Get()};
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11SamplerState* samps[1] = {ctrl_sampler_.Get()};
    ctx->PSSetSamplers(0, 1, samps);

    const UINT stride = sizeof(CtrlVertex);
    const UINT offset = 0;

    // Stage 1: Opaque Quest 3 Touch Plus controllers
    ctx->OMSetDepthStencilState(has_depth ? ctrl_ds_.Get() : nullptr, 0);
    for (int h = 0; h < 2; ++h) {
        const bool pose_ok = frame.hands[h].aim_valid || frame.hands[h].grip_valid;
        if (!frame.hands[h].active || !pose_ok || !ctrl_mesh_[h].vb || ctrl_mesh_[h].vertex_count == 0)
            continue;
        const XrPoseData& ctrl_pose = frame.hands[h].aim_valid ? frame.hands[h].aim_pose : frame.hands[h].grip_pose;
        const ColMajorMat4 model = BuildOpenXrModelMatrix(ctrl_pose);
        const ColMajorMat4 mvp = MultiplyColMajorMat4(vp, model);

        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(ctrl_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            CtrlCbData d{};
            std::memcpy(d.mvp, mvp.m, sizeof(d.mvp));
            std::memcpy(d.model, model.m, sizeof(d.model));
            if (frame.hands[h].thumbrest_touch) {
                d.tint[0] = 0.85f; d.tint[1] = 1.10f; d.tint[2] = 1.18f; d.tint[3] = 1.0f;
                d.params[2] = 0.85f;
            } else if (frame.mode == VrInteractMode::ViewControl) {
                d.tint[0] = 1.05f; d.tint[1] = 0.98f; d.tint[2] = 0.88f; d.tint[3] = 1.0f;
                d.params[2] = 0.20f;
            } else {
                d.tint[0] = d.tint[1] = d.tint[2] = d.tint[3] = 1.0f;
            }
            d.params[0] = ctrl_mesh_[h].has_texture ? 1.0f : 0.0f;
            d.params[1] = 1.0f;
            d.params[3] = 0.0f;
            // OpenXR treats both _SRGB and non-sRGB UNORM swapchains as linear shader output (RTV does encoding if _SRGB).
            (void)dst_is_srgb;
            d.extra[0] = 1.0f;
            std::memcpy(m.pData, &d, sizeof(d));
            ctx->Unmap(ctrl_cb_.Get(), 0);
        }

        ID3D11Buffer* vb_ctrl[1] = {ctrl_mesh_[h].vb.Get()};
        ctx->IASetVertexBuffers(0, 1, vb_ctrl, &stride, &offset);
        ID3D11ShaderResourceView* srvs[2] = {ctrl_mesh_[h].has_texture ? ctrl_mesh_[h].srv.Get() : nullptr, nullptr};
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->Draw(ctrl_mesh_[h].vertex_count, 0);
    }

    // Stage 2: Back-to-front 3D spatial panels
    ctx->OMSetDepthStencilState(has_depth ? ctrl_ds_readonly_.Get() : nullptr, 0);
    struct QuadDrawItem {
        float dist_sq = 0.0f;
        XrPoseData pose{};
        float width_m = 0.0f;
        float height_m = 0.0f;
        ID3D11ShaderResourceView* srv = nullptr;
        bool srgb_to_linear = false;
        bool flip_y = false;
        bool key_black_bg = false;
        float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
        ID3D11ShaderResourceView* cursor_srv = nullptr;
        float cur_u0 = 0.0f, cur_v0 = 0.0f, cur_inv_w = 0.0f, cur_inv_h = 0.0f;
    };
    QuadDrawItem qitems[4]{};
    int qcount = 0;

    auto dist_sq_to_eye = [&](const XrPoseData& p) -> float {
        const Vec3 d{p.pos[0] - eye_p.x, p.pos[1] - eye_p.y, p.pos[2] - eye_p.z};
        return Dot(d, d);
    };

    if (frame.panel_pose_valid) {
        if (frame.show_game_hud && hud.ready && hud.srv) {
            const float eff_aspect = std::clamp(hud.aspect, 0.50f, 2.50f);
            QuadDrawItem& q = qitems[qcount++];
            q.dist_sq = dist_sq_to_eye(frame.panel_pose);
            q.pose = frame.panel_pose;
            q.width_m = frame.panel_width_m;
            q.height_m = frame.panel_width_m / eff_aspect;
            q.srv = hud.srv;
            q.srgb_to_linear = hud.is_srgb;
            q.flip_y = hud.flip_y;
            q.key_black_bg = !hud.true_alpha;
            q.u0 = hud.crop_u0;
            q.v0 = hud.crop_v0;
            q.u1 = hud.crop_u1;
            q.v1 = hud.crop_v1;
            if (cursor_active_ && cursor_srv_) {
                q.cursor_srv = cursor_srv_.Get();
                q.cur_u0 = cursor_u0_;
                q.cur_v0 = cursor_v0_;
                q.cur_inv_w = cursor_inv_w_;
                q.cur_inv_h = cursor_inv_h_;
            }
        } else if (frame.shared_panel_vm.visible && shared_ui_panel_.srv) {
            QuadDrawItem& q = qitems[qcount++];
            q.dist_sq = dist_sq_to_eye(frame.shared_panel_vm.pose);
            q.pose = frame.shared_panel_vm.pose;
            q.width_m = frame.shared_panel_vm.width_m;
            q.height_m = frame.shared_panel_vm.height_m;
            q.srv = shared_ui_panel_.srv.Get();
            q.srgb_to_linear = true;
            if (frame.shared_panel_vm.reticle_active && reticle_srv_ &&
                shared_ui_panel_.width > 0 && shared_ui_panel_.height > 0) {
                const float rw = 24.0f / static_cast<float>(shared_ui_panel_.width);
                const float rh = 24.0f / static_cast<float>(shared_ui_panel_.height);
                q.cursor_srv = reticle_srv_.Get();
                q.cur_u0 = frame.shared_panel_vm.reticle_u - rw * 0.5f;
                q.cur_v0 = frame.shared_panel_vm.reticle_v - rh * 0.5f;
                q.cur_inv_w = 1.0f / rw;
                q.cur_inv_h = 1.0f / rh;
            }
        }
    }
    for (int h = 0; h < 2; ++h) {
        if (frame.wrist_vm[h].visible && wrist_panel_[h].srv && qcount < 4) {
            QuadDrawItem& q = qitems[qcount++];
            q.dist_sq = dist_sq_to_eye(frame.wrist_vm[h].pose);
            q.pose = frame.wrist_vm[h].pose;
            q.width_m = frame.wrist_vm[h].width_m;
            q.height_m = frame.wrist_vm[h].height_m;
            q.srv = wrist_panel_[h].srv.Get();
            q.srgb_to_linear = true;
            if (frame.wrist_vm[h].reticle_active && reticle_srv_ &&
                wrist_panel_[h].width > 0 && wrist_panel_[h].height > 0) {
                const float rw = 24.0f / static_cast<float>(wrist_panel_[h].width);
                const float rh = 24.0f / static_cast<float>(wrist_panel_[h].height);
                q.cursor_srv = reticle_srv_.Get();
                q.cur_u0 = frame.wrist_vm[h].reticle_u - rw * 0.5f;
                q.cur_v0 = frame.wrist_vm[h].reticle_v - rh * 0.5f;
                q.cur_inv_w = 1.0f / rw;
                q.cur_inv_h = 1.0f / rh;
            }
        }
    }
    if (frame.overlay_vm.visible && overlay_panel_.srv && qcount < 4) {
        QuadDrawItem& q = qitems[qcount++];
        q.dist_sq = dist_sq_to_eye(frame.overlay_vm.pose);
        q.pose = frame.overlay_vm.pose;
        q.width_m = frame.overlay_vm.width_m;
        q.height_m = frame.overlay_vm.height_m;
        q.srv = overlay_panel_.srv.Get();
        q.srgb_to_linear = true;
    }
    std::sort(qitems, qitems + qcount, [](const QuadDrawItem& a, const QuadDrawItem& b) {
        return a.dist_sq > b.dist_sq;
    });
    for (int i = 0; i < qcount; ++i) {
        const auto& q = qitems[i];
        DrawSpatialQuad(ctx, vp, q.pose, q.width_m, q.height_m, q.srv, q.srgb_to_linear, q.flip_y, q.key_black_bg,
                        q.u0, q.v0, q.u1, q.v1, q.cursor_srv, q.cur_u0, q.cur_v0, q.cur_inv_w, q.cur_inv_h);
    }

    // Stage 3: Smooth fading laser rays
    CtrlVertex ray_verts[12]{};
    UINT ray_vert_count = 0;
    for (int h = 0; h < 2; ++h) {
        if (!frame.rays[h].visible)
            continue;
        const Vec3 a = frame.rays[h].origin;
        const Vec3 b = frame.rays[h].end;
        const Vec3 dir = b - a;
        const float len = Length(dir);
        if (len < 1e-4f)
            continue;
        const Vec3 dn = dir * (1.0f / len);
        const Vec3 to_eye = eye_p - (a + b) * 0.5f;
        Vec3 side = Cross(dn, to_eye);
        if (Length(side) < 1e-4f)
            side = Cross(dn, Vec3{0.0f, 1.0f, 0.0f});
        if (Length(side) < 1e-4f)
            side = Cross(dn, Vec3{1.0f, 0.0f, 0.0f});
        side = Normalize(side) * 0.0040f;

        auto push_v = [&](const Vec3& p, float u, float v, const float c[4]) {
            if (ray_vert_count >= 12u)
                return;
            CtrlVertex& cv = ray_verts[ray_vert_count++];
            cv = {};
            cv.pos[0] = p.x; cv.pos[1] = p.y; cv.pos[2] = p.z;
            cv.norm[1] = 1.0f;
            cv.uv[0] = u; cv.uv[1] = v;
            std::memcpy(cv.col, c, sizeof(cv.col));
        };
        const float* c = frame.rays[h].color;
        const Vec3 p0 = a - side, p1 = a + side, p2 = b + side * 0.60f, p3 = b - side * 0.60f;
        push_v(p0, 0.0f, 0.0f, c);
        push_v(p1, 0.0f, 1.0f, c);
        push_v(p2, 1.0f, 1.0f, c);
        push_v(p0, 0.0f, 0.0f, c);
        push_v(p2, 1.0f, 1.0f, c);
        push_v(p3, 0.0f, 0.0f, c);
    }

    if (ray_vert_count > 0u) {
        ColMajorMat4 identity{};
        identity.m[0] = identity.m[5] = identity.m[10] = identity.m[15] = 1.0f;

        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(ray_vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, ray_verts, ray_vert_count * sizeof(CtrlVertex));
            ctx->Unmap(ray_vb_.Get(), 0);
        }
        if (SUCCEEDED(ctx->Map(ctrl_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            CtrlCbData d{};
            std::memcpy(d.mvp, vp.m, sizeof(d.mvp));
            std::memcpy(d.model, identity.m, sizeof(d.model));
            d.tint[0] = d.tint[1] = d.tint[2] = d.tint[3] = 1.0f;
            d.params[3] = 1.0f;
            d.extra[0] = 1.0f;
            std::memcpy(m.pData, &d, sizeof(d));
            ctx->Unmap(ctrl_cb_.Get(), 0);
        }

        ID3D11Buffer* vb_ray[1] = {ray_vb_.Get()};
        ID3D11ShaderResourceView* null_srvs[2] = {nullptr, nullptr};
        ctx->IASetVertexBuffers(0, 1, vb_ray, &stride, &offset);
        ctx->PSSetShaderResources(0, 2, null_srvs);
        ctx->Draw(ray_vert_count, 0);
    }

    ID3D11ShaderResourceView* null_srvs[2] = {nullptr, nullptr};
    ID3D11RenderTargetView* null_rtv[1] = {nullptr};
    ctx->PSSetShaderResources(0, 2, null_srvs);
    ctx->OMSetRenderTargets(1, null_rtv, nullptr);
}

} // namespace hksr::vr::bridge
