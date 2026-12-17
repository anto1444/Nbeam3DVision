/*
Nbeam 3D Vision: shader effect overlay
Copyright (C) 2025 mausimus (mausimus.net)
https://github.com/mausimus/ShaderBeam
MIT License
*/

#include "stdafx.h"
#include <filesystem>
#include <fstream>
#include <iterator>

#include "SinglePassShaderProfile.h"
#include "Helpers.h"

namespace Nbeam
{

void SinglePassShaderProfile::SetShader(const wchar_t* filename, D3D10_SHADER_MACRO* macros, const RenderContext& renderContext)
{
    // the .hlsl file is read here and compiled through the bytecode cache (it has no #include)
    std::string source;
    {
        // relative to the folder of the exe, not to the current folder of the process (a file dialog changes it: "Unable to open shader file")
        std::filesystem::path path(filename);
        if(path.is_relative())
        {
            wchar_t exe[MAX_PATH * 2] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
            path = std::filesystem::path(exe).parent_path() / path;
        }
        std::ifstream in(path, std::ios::binary);
        if(!in)
            throw std::runtime_error("Unable to open shader file:\n" + Helpers::WCharToString(filename));
        source.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const std::string name = Helpers::WCharToString(filename);
    const UINT        flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS;

    winrt::com_ptr<ID3DBlob> vertexBlob, pixelBlob;
    std::string              errors;

    if(FAILED(Helpers::CompileCached(source.data(), source.size(), name.c_str(), macros, "VSmain", "vs_5_0", flags, vertexBlob, errors)))
    {
        OutputDebugStringA(errors.c_str());
        throw std::runtime_error("Unable to compile vertex shader:\n" + name + "\n" + errors);
    }
    THROW(renderContext.device->CreateVertexShader(vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize(), NULL, m_vertexShader.put()), "Unable to create vertex shader");

    if(FAILED(Helpers::CompileCached(source.data(), source.size(), name.c_str(), macros, "PSmain", "ps_5_0", flags, pixelBlob, errors)))
    {
        OutputDebugStringA(errors.c_str());
        throw std::runtime_error("Unable to compile pixel shader from\n" + name + "\n" + errors);
    }
    THROW(renderContext.device->CreatePixelShader(pixelBlob->GetBufferPointer(), pixelBlob->GetBufferSize(), NULL, m_pixelShader.put()), "Unable to create pixel shader");
}

void SinglePassShaderProfile::SetParameterBuffer(void* data, int size, const RenderContext& renderContext)
{
    m_parametersBuffer = data;
    m_parametersSize   = size;

    D3D11_BUFFER_DESC constantBufferDesc {};
    constantBufferDesc.ByteWidth      = (size + 0xf) & 0xfffffff0;
    constantBufferDesc.Usage          = D3D11_USAGE_DYNAMIC;
    constantBufferDesc.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    constantBufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    THROW(renderContext.device->CreateBuffer(&constantBufferDesc, nullptr, m_constantBuffer.put()), "Unable to create constant buffer");
}

void SinglePassShaderProfile::CreatePipeline(const RenderContext& renderContext)
{
    D3D11_SAMPLER_DESC samplerDesc = {};
    samplerDesc.Filter             = D3D11_FILTER_MIN_MAG_MIP_POINT;
    samplerDesc.AddressU           = D3D11_TEXTURE_ADDRESS_BORDER;
    samplerDesc.AddressV           = D3D11_TEXTURE_ADDRESS_BORDER;
    samplerDesc.AddressW           = D3D11_TEXTURE_ADDRESS_BORDER;
    samplerDesc.BorderColor[0]     = 0.0f;
    samplerDesc.BorderColor[1]     = 0.0f;
    samplerDesc.BorderColor[2]     = 0.0f;
    samplerDesc.BorderColor[3]     = 0.0f;
    samplerDesc.ComparisonFunc     = D3D11_COMPARISON_NEVER;
    renderContext.device->CreateSamplerState(&samplerDesc, m_samplerState.put());
}

void SinglePassShaderProfile::RenderPipeline(const RenderContext& renderContext)
{
    renderContext.deviceContext->VSSetShader(m_vertexShader.get(), NULL, 0);
    renderContext.deviceContext->PSSetShader(m_pixelShader.get(), NULL, 0);

    renderContext.deviceContext->IASetInputLayout(NULL);
    renderContext.deviceContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ID3D11Buffer* buffer[1] = { m_constantBuffer.get() };
    renderContext.deviceContext->VSSetConstantBuffers(0, 1, buffer);
    renderContext.deviceContext->PSSetConstantBuffers(0, 1, buffer);

    ID3D11ShaderResourceView* shaderInputs[MAX_INPUTS];
    for(int slot = 0; slot < renderContext.inputSlots.size(); slot++)
        shaderInputs[slot] = renderContext.inputTextureViews[renderContext.inputSlots[slot]].get();
    OverrideInputs(renderContext, std::span<ID3D11ShaderResourceView*>(shaderInputs, renderContext.inputSlots.size()));

    renderContext.deviceContext->PSSetShaderResources(2, (UINT)renderContext.inputSlots.size(), shaderInputs);

    ID3D11SamplerState* samplers[1] = { m_samplerState.get() };
    renderContext.deviceContext->PSSetSamplers(2, 1, samplers);

    renderContext.deviceContext->Draw(3, 0);

    ID3D11ShaderResourceView* nullv[] = { nullptr };
    renderContext.deviceContext->PSSetShaderResources(2, 1, nullv);

    ID3D11Buffer* nullb[1] = { nullptr };
    renderContext.deviceContext->VSSetConstantBuffers(0, 1, nullb);
    renderContext.deviceContext->PSSetConstantBuffers(0, 1, nullb);

    ID3D11SamplerState* nulls[1] = { nullptr };
    renderContext.deviceContext->PSSetSamplers(2, 1, nulls);
}

void SinglePassShaderProfile::UpdateParameters(const RenderContext& renderContext)
{
    D3D11_MAPPED_SUBRESOURCE mappedSubresource;
    renderContext.deviceContext->Map(m_constantBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedSubresource);
    memcpy(mappedSubresource.pData, m_parametersBuffer, m_parametersSize);
    renderContext.deviceContext->Unmap(m_constantBuffer.get(), 0);
}

void SinglePassShaderProfile::OverrideInputs(const RenderContext& renderContext, const std::span<ID3D11ShaderResourceView*>& inputs) { }

void SinglePassShaderProfile::Destroy()
{
    m_constantBuffer = nullptr;
    m_samplerState   = nullptr;
    m_pixelShader    = nullptr;
    m_vertexShader   = nullptr;
}
} // namespace Nbeam