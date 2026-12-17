/*
Nbeam 3D Vision: shader effect overlay -- 3D source decoding
MIT License
*/

#include "stdafx.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include "StereoConvert.h"
#include "Helpers.h"

namespace Nbeam
{

static const char kStereoHlsl[] = R"HLSL(
cbuffer Params : register(b0)
{
    uint  mode;     // 0 = as captured (Auto, nothing detected yet), 1 = side by side, 2 = top and bottom, 3 = checkerboard, 4 = AI depth, 5 = downscale
    uint  eye;      // 0 = left, 1 = right
    uint  width;
    uint  height;
    float strength; // AI depth: maximum parallax, fraction of the width
    float conv;     // AI depth: depth (0..1) that stays on the screen plane
    uint  flags;    // bit 0: show the depth map, bit 1: source is sRGB-decoded (re-encode)
    uint  outW;
    uint  outH;
    float halo;     // AI depth: anti-halo search radius, fraction of the width
    float shift;    // SBS / TB / Checkerboard: convergence, horizontal shift of this eye (fraction of the width, + = the picture moves right)
    uint  pad2;
};

Texture2D<float4> src : register(t0);
Texture2D<float>  depthTex : register(t1);
SamplerState      lin : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSmain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv  = uv;
    return o;
}

float4 PSmain(VSOut i) : SV_Target
{
    if(mode == 5)
    {
        // average of 4x4 taps spread over the footprint of the destination pixel
        float2 fp = float2(width, height) / float2(outW, outH);
        float3 acc = float3(0.0, 0.0, 0.0);
        [unroll] for(int y = 0; y < 4; y++)
        [unroll] for(int x = 0; x < 4; x++)
        {
            float2 o = ((float2(x, y) + 0.5) / 4.0 - 0.5) * fp / float2(width, height);
            acc += src.SampleLevel(lin, i.uv + o, 0.0).rgb;
        }
        acc = saturate(acc / 16.0);
        if(flags & 2)
            acc = pow(acc, 1.0 / 2.2);
        return float4(acc, 1.0);
    }
    if(mode == 4)
    {
        // parallax from the depth map: near objects move right in the left eye, left in the right eye.
        // Backward warp: the depth is read where the shifted pixel comes from (3 refinement steps).
        float sgn = eye == 0 ? 1.0 : -1.0;
        float2 duv = i.uv;
        float d = 0.5;
        [unroll] for(int k = 0; k < 3; k++)
        {
            d = depthTex.SampleLevel(lin, duv, 0.0);
            // anti-halo: the farthest depth around the pixel (horizontally, the direction of the shift), so the depth of a
            // foreground object does not spill onto the background next to it and drag the object's colours along.
            // Negative value: same, inverted (the nearest depth around the pixel), for an inverted depth map
            [branch] if(halo > 0.0)
            {
                [unroll] for(int t = -4; t <= 4; t++)
                    d = min(d, depthTex.SampleLevel(lin, duv + float2(t * 0.25 * halo, 0.0), 0.0));
            }
            else if(halo < 0.0)
            {
                [unroll] for(int t = -4; t <= 4; t++)
                    d = max(d, depthTex.SampleLevel(lin, duv + float2(t * 0.25 * halo, 0.0), 0.0));
            }
            duv = float2(i.uv.x - (d - conv) * strength * 0.5 * sgn, i.uv.y);
        }
        if(flags & 1)
            return float4(d, d, d, 1.0);
        // left and right edges: straight black bands as wide as the largest shift, identical in both eyes (on the screen plane),
        // instead of stretched / repeated edge pixels that make ragged borders
        float band = max(conv, 1.0 - conv) * strength * 0.5;
        if(i.uv.x < band || i.uv.x > 1.0 - band || duv.x < 0.0 || duv.x > 1.0)
            return float4(0.0, 0.0, 0.0, 1.0);
        return src.SampleLevel(lin, duv, 0.0);
    }
    if(mode == 0)
        return src.SampleLevel(lin, i.uv, 0.0); // Auto, nothing detected yet: the 2D picture as it is
    // convergence (SBS / TB / Checkerboard): each eye is moved sideways, the uncovered edge is black
    float x = i.uv.x - shift;
    if(x < 0.0 || x > 1.0)
        return float4(0.0, 0.0, 0.0, 1.0);
    if(mode == 1)
    {
        float2 uv = float2(x * 0.5 + 0.5 * eye, i.uv.y);
        return src.SampleLevel(lin, uv, 0.0);
    }
    if(mode == 2)
    {
        float2 uv = float2(x, i.uv.y * 0.5 + 0.5 * eye);
        return src.SampleLevel(lin, uv, 0.0);
    }
    if(mode >= 6)
    {
        // interlaced: mode 6 = rows (left eye on even rows), mode 7 = columns (left eye on even columns); the missing lines of the
        // requested eye are the average of the two neighbouring lines (which both belong to that eye)
        int2 q = int2((int)(x * width), (int)i.pos.y);
        int2 mx = int2(width - 1, height - 1);
        int  par = mode == 6 ? q.y : q.x;
        if((uint)(par & 1) == eye)
            return src.Load(int3(q, 0));
        int2 st = mode == 6 ? int2(0, 1) : int2(1, 0);
        float4 u = src.Load(int3(clamp(q + st, int2(0, 0), mx), 0));
        float4 v = src.Load(int3(clamp(q - st, int2(0, 0), mx), 0));
        return (u + v) * 0.5;
    }
    // checkerboard: left eye on pixels with (x + y) even, right eye on odd; the missing pixels of the
    // requested eye are the average of the four neighbours (which all belong to that eye)
    int2 p = int2((int)(x * width), (int)i.pos.y);
    if((uint)((p.x + p.y) & 1) == eye)
        return src.Load(int3(p, 0));
    int2 m = int2(width - 1, height - 1);
    float4 a = src.Load(int3(clamp(p + int2(1, 0), int2(0, 0), m), 0));
    float4 b = src.Load(int3(clamp(p + int2(-1, 0), int2(0, 0), m), 0));
    float4 c = src.Load(int3(clamp(p + int2(0, 1), int2(0, 0), m), 0));
    float4 d = src.Load(int3(clamp(p + int2(0, -1), int2(0, 0), m), 0));
    return (a + b + c + d) * 0.25;
}
)HLSL";

static void Compile(const char* entry, const char* profile, winrt::com_ptr<ID3DBlob>& blob)
{
    std::string errors;
    HRESULT     hr = Helpers::CompileCached(kStereoHlsl, sizeof(kStereoHlsl) - 1, "StereoConvert", nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, blob, errors);
    if(FAILED(hr))
        throw std::runtime_error(std::string("Unable to compile 3D source shader: ") + errors);
}

void StereoConverter::WarmCache()
{
    try
    {
        winrt::com_ptr<ID3DBlob> vs, ps;
        Compile("VSmain", "vs_5_0", vs);
        Compile("PSmain", "ps_5_0", ps);
    }
    catch(...)
    {
    }
}

void StereoConverter::Create(const winrt::com_ptr<ID3D11Device>& device)
{
    winrt::com_ptr<ID3DBlob> vs, ps;
    Compile("VSmain", "vs_5_0", vs);
    Compile("PSmain", "ps_5_0", ps);
    THROW(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, m_vs.put()), "Unable to create 3D vertex shader");
    THROW(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, m_ps.put()), "Unable to create 3D pixel shader");

    D3D11_BUFFER_DESC bd {};
    bd.ByteWidth      = 48;
    bd.Usage          = D3D11_USAGE_DYNAMIC;
    bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    THROW(device->CreateBuffer(&bd, nullptr, m_cb.put()), "Unable to create 3D constant buffer");

    D3D11_SAMPLER_DESC sd {};
    sd.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD         = D3D11_FLOAT32_MAX;
    THROW(device->CreateSamplerState(&sd, m_sampler.put()), "Unable to create 3D sampler");
}

void StereoConverter::Destroy()
{
    m_sampler = nullptr;
    m_cb      = nullptr;
    m_ps      = nullptr;
    m_vs      = nullptr;
}

void StereoConverter::SetParams(ID3D11DeviceContext* ctx, const unsigned (&p)[12])
{
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if(SUCCEEDED(ctx->Map(m_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        memcpy(mapped.pData, p, sizeof(p));
        ctx->Unmap(m_cb.get(), 0);
    }
}

void StereoConverter::Draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source, ID3D11ShaderResourceView* depth, ID3D11RenderTargetView* target, unsigned vpW, unsigned vpH)
{
    D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)vpW, (float)vpH, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_vs.get(), nullptr, 0);
    ctx->PSSetShader(m_ps.get(), nullptr, 0);
    ID3D11Buffer* cb = m_cb.get();
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* srvs[2] = { source, depth };
    ctx->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState* ss = m_sampler.get();
    ctx->PSSetSamplers(0, 1, &ss);

    ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrv[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, nullSrv);
    ID3D11RenderTargetView* nullRtv = nullptr;
    ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    ID3D11Buffer* nullCb = nullptr;
    ctx->PSSetConstantBuffers(0, 1, &nullCb);
    ID3D11SamplerState* nullSs = nullptr;
    ctx->PSSetSamplers(0, 1, &nullSs);
}

void StereoConverter::Convert(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, StereoSource format, Eye eye, unsigned width, unsigned height,
                              ID3D11ShaderResourceView* depth, const AiDepthConfig* ai)
{
    if(!m_vs || format == StereoSource::Off)
        return;
    if(format == StereoSource::Katanga)
        format = StereoSource::SideBySide; // (received side by side)
    if(format == StereoSource::AiDepth && (!depth || !ai))
        return;

    unsigned p[12] = { (unsigned)format + ((int)format >= 5 ? 1u : 0u), (unsigned)eye, width, height, 0, 0, 0, 0, 0, 0, 0, 0 };
    if(format == StereoSource::AiDepth)
    {
        const float strength = ai->strength * 0.01f;
        const float conv     = ai->convergence * 0.01f;
        memcpy(&p[4], &strength, sizeof(float));
        memcpy(&p[5], &conv, sizeof(float));
        p[6] = ai->showDepth ? 1u : 0u;
        const float halo = ai->antiHalo * 0.01f * 0.012f; // 100 % = 1.2% of the width (slider -300 to 300 %, negative = inverted)
        memcpy(&p[9], &halo, sizeof(float));
    }
    else if(ai)
    {
        // convergence of the 3D formats (the 2D to 3D setting): 50 = as captured, below = in front of the screen, above = behind;
        // up to 1.5 % of the width each way. Crossed (in front): the left eye moves right, the right eye left.
        const float total = (50.0f - ai->convergence) / 50.0f * 0.015f;
        const float shift = (eye == Eye::Left ? 0.5f : -0.5f) * total;
        memcpy(&p[10], &shift, sizeof(float));
    }
    SetParams(ctx, p);
    Draw(ctx, source, depth, target, width, height);
}

void StereoConverter::Downscale(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, unsigned srcW, unsigned srcH, unsigned dstW, unsigned dstH, bool srcIsSrgb)
{
    if(!m_vs)
        return;
    unsigned p[12] = { 5, 0, srcW, srcH, 0, 0, srcIsSrgb ? 2u : 0u, dstW, dstH, 0, 0, 0 };
    SetParams(ctx, p);
    Draw(ctx, source, nullptr, target, dstW, dstH);
}

} // namespace Nbeam
