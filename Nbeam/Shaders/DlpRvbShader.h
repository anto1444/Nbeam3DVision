/*
Nbeam 3D Vision: shader effect overlay
DLP RVB: a colour-sequential effect inspired by a DLP colour wheel. At every new image the picture is lit in a different colour, kept for all its SubFrames:
red then cyan, or red, green, blue with "3 Colors". Idea taken from the ReShade filter "DLP Rainbow" (colour masks cycling with the frame count).
Separate from the BFI shader (bfi.hlsl): it has its own small pass.
*/

#pragma once

#include <d3dcompiler.h>
#include "ShaderProfile.h"
#include "Helpers.h"
#include "PhaseLock.h"

namespace Nbeam
{

class DlpRvbShader : public ShaderProfile
{
public:
    int m_threeColors { 0 };

    DlpRvbShader()
    {
        m_name = "DLP RVB";
        AddParameter("3 Colors",
                     "Colours of the sequence, one per image.\n"
                     "- Off: red, cyan, red, cyan...\n"
                     "- On: red, green, blue, red, green, blue...",
                     &m_threeColors,
                     0,
                     1);
    }

    void Create(const RenderContext& renderContext)
    {
        static const char hlsl[] = R"HLSL(
cbuffer Params : register(b0) { float4 mask; };
Texture2D<float4> src : register(t0);
float4 VSmain(uint id : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position
{
    uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 PSmain(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float4 c = src.Load(int3(int2(pos.xy), 0));
    return float4(c.rgb * mask.rgb, c.a);
}
)HLSL";
        winrt::com_ptr<ID3DBlob> vs, ps;
        auto compile = [&](const char* entry, const char* profile, winrt::com_ptr<ID3DBlob>& blob) {
            std::string errors;
            if(FAILED(Helpers::CompileCached(hlsl, sizeof(hlsl) - 1, "DlpRvb", nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, blob, errors)))
                throw std::runtime_error(std::string("Unable to compile DLP RVB shader: ") + errors);
        };
        compile("VSmain", "vs_5_0", vs);
        compile("PSmain", "ps_5_0", ps);
        THROW(renderContext.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, m_vs.put()), "Unable to create DLP RVB vertex shader");
        THROW(renderContext.device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, m_ps.put()), "Unable to create DLP RVB pixel shader");
        D3D11_BUFFER_DESC bd {};
        bd.ByteWidth      = 16;
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        THROW(renderContext.device->CreateBuffer(&bd, nullptr, m_cb.put()), "Unable to create DLP RVB constant buffer");
        m_tick = 5; // the first image (subframe 0) moves it to the first colour
    }

    void Destroy()
    {
        m_cb = nullptr;
        m_ps = nullptr;
        m_vs = nullptr;
    }

    void Render(const RenderContext& renderContext)
    {
        // one colour per image: it moves on at the first subframe of each new image and stays for all its SubFrames
        if(renderContext.subFrameNo == 0)
            m_tick = (m_tick + 1) % 6; // 6 = the common multiple of 2 and 3: the sequence stays in step when "3 Colors" is switched
        static const float colors2[2][3] = { { 1, 0, 0 }, { 0, 1, 1 } };
        static const float colors3[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        const float*       c             = m_threeColors != 0 ? colors3[m_tick % 3] : colors2[m_tick % 2];

        // BFI phase lock, a cycle one refresh shorter: the light is raised in this same pass so the brightness stays even
        float gain = 1.0f;
        if(renderContext.cycleGain < 0.9995f)
        {
            const bool linear = renderContext.options.hardwareSrgb || renderContext.options.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
            gain              = PhaseGainOnPicture(renderContext.cycleGain, linear);
        }

        auto* ctx = renderContext.deviceContext.get();
        D3D11_MAPPED_SUBRESOURCE mapped {};
        if(SUCCEEDED(ctx->Map(m_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            float v[4] = { c[0] * gain, c[1] * gain, c[2] * gain, 0 };
            memcpy(mapped.pData, v, sizeof(v));
            ctx->Unmap(m_cb.get(), 0);
        }
        D3D11_TEXTURE2D_DESC td {};
        renderContext.outputTexture->GetDesc(&td);
        D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)td.Width, (float)td.Height, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ID3D11RenderTargetView* rtv = renderContext.outputTargetView.get();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(m_vs.get(), nullptr, 0);
        ctx->PSSetShader(m_ps.get(), nullptr, 0);
        ID3D11Buffer* cb = m_cb.get();
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* srv = renderContext.inputTextureViews[renderContext.inputSlots[0]].get();
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(0, 1, &nullSrv);
        ID3D11RenderTargetView* nullRtv = nullptr;
        ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    }

private:
    winrt::com_ptr<ID3D11VertexShader> m_vs;
    winrt::com_ptr<ID3D11PixelShader>  m_ps;
    winrt::com_ptr<ID3D11Buffer>       m_cb;
    int                                m_tick { 0 };
};
} // namespace Nbeam
