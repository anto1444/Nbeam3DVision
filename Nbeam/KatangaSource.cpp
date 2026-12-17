/*
Nbeam 3D Vision: shader effect overlay -- Katanga source
MIT License
*/

#include "stdafx.h"

#include "KatangaSource.h"
#include "Common.h"
#include "Helpers.h"

#include <sddl.h>
#include <cmath>
#include <cstdio>
#include <vector>

namespace Nbeam
{

namespace
{
const wchar_t kMapName[]   = L"Local\\KatangaMappedFile";
const wchar_t kMutexName[] = L"KatangaSetupMutex";
HANDLE        g_setupMutex = nullptr;

const char kKatangaHlsl[] = R"HLSL(
cbuffer Params : register(b0) { float4 a; float4 b; }; // a = u offset, u scale, white, 0 ; b = decode, encode, 0, 0
Texture2D<float4> src : register(t0);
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
float3 Dec(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float3 Enc(float3 c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055; }
float4 PSmain(VSOut i) : SV_Target
{
    float3 c = src.SampleLevel(lin, float2(a.x + i.uv.x * a.y, i.uv.y), 0).rgb;
    if(b.x > 0.5)
        c = Dec(saturate(c));
    if(b.y > 0.5)
        c = Enc(saturate(c));
    return float4(c * a.z, 1.0);
}
)HLSL";

// typeless pictures are read as their usual format
DXGI_FORMAT ViewFormat(DXGI_FORMAT f)
{
    switch(f)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return f;
    }
}

bool IsSrgb(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}

bool IsFloat(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R32G32B32A32_FLOAT || f == DXGI_FORMAT_R11G11B10_FLOAT;
}
} // namespace

void KatangaReceiver::CreateSetupMutex()
{
    if(g_setupMutex)
        return;
    // opened to every program of the signed-in user: Nbeam may run as administrator and the game not
    SECURITY_ATTRIBUTES sa { sizeof(sa), nullptr, FALSE };
    const bool          made = ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;IU)(A;;GA;;;BA)(A;;GA;;;SY)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr) != 0;
    g_setupMutex             = CreateMutexW(made ? &sa : nullptr, FALSE, kMutexName);
    if(made)
        LocalFree(sa.lpSecurityDescriptor);
}

unsigned KatangaReceiver::ReadHandle()
{
    // opened and closed each time: when the game leaves, the file disappears with it
    unsigned value = 0;
    if(HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, kMapName))
    {
        if(const void* view = MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(unsigned)))
        {
            value = *static_cast<const volatile unsigned*>(view);
            UnmapViewOfFile(view);
        }
        CloseHandle(map);
    }
    return value;
}

void KatangaReceiver::Close()
{
    m_copySrv     = nullptr;
    m_copy        = nullptr;
    m_keyed       = nullptr;
    m_shared      = nullptr;
    m_link.handle = 0;
}

void KatangaReceiver::Reset()
{
    Close();
    m_vs      = nullptr;
    m_ps      = nullptr;
    m_cb      = nullptr;
    m_sampler = nullptr;
    m_device  = nullptr;
    m_readAt  = 0;
    m_failAt  = 0;
    g_katangaState = KATANGA_WAITING;
}

bool KatangaReceiver::Open(ID3D11Device* device, unsigned handle)
{
    Close();
    winrt::com_ptr<ID3D11Texture2D> shared;
    const HRESULT hr = device->OpenSharedResource((HANDLE)(ULONG_PTR)handle, __uuidof(ID3D11Texture2D), shared.put_void());
    if(FAILED(hr) || !shared)
    {
        LsLog("Katanga: shared picture 0x%08X cannot be opened (0x%08X)", handle, (unsigned)hr);
        return false;
    }
    D3D11_TEXTURE2D_DESC d {};
    shared->GetDesc(&d);
    if(d.Width < 2 || !d.Height || d.SampleDesc.Count != 1)
    {
        LsLog("Katanga: picture %ux%u x%u not handled", d.Width, d.Height, d.SampleDesc.Count);
        return false;
    }
    const DXGI_FORMAT view = ViewFormat(d.Format);
    // a copy of its own: always readable by the shader, whatever the game asked for its texture
    D3D11_TEXTURE2D_DESC c = d;
    c.MipLevels            = 1;
    c.ArraySize            = 1;
    c.Usage                = D3D11_USAGE_DEFAULT;
    c.BindFlags            = D3D11_BIND_SHADER_RESOURCE;
    c.CPUAccessFlags       = 0;
    c.MiscFlags            = 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC s {};
    s.Format              = view;
    s.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
    s.Texture2D.MipLevels = 1;
    if(FAILED(device->CreateTexture2D(&c, nullptr, m_copy.put())) || FAILED(device->CreateShaderResourceView(m_copy.get(), &s, m_copySrv.put())))
    {
        LsLog("Katanga: picture format %d not handled", (int)d.Format);
        m_copy    = nullptr;
        m_copySrv = nullptr;
        return false;
    }
    m_shared       = shared;
    m_keyed        = shared.try_as<IDXGIKeyedMutex>();
    m_srcFloat     = IsFloat(view);
    m_srcLinear    = m_srcFloat || IsSrgb(view);
    m_link.handle  = handle;
    g_katangaEyeW  = d.Width / 2;
    g_katangaEyeH  = d.Height;
    LsLog("Katanga: connected, %ux%u per eye, format %d%s", d.Width / 2, d.Height, (int)d.Format, m_keyed ? ", keyed mutex" : "");
    return true;
}

bool KatangaReceiver::Update(ID3D11Device* device)
{
    if(!device)
        return false;
    if(m_device.get() != device)
    {
        Reset(); // new device (restart of the renderer): everything is made again
        m_device.copy_from(device);
    }
    const unsigned long long now = GetTickCount64();
    if(m_readAt && now - m_readAt < 100)
        return m_shared != nullptr;
    m_readAt = now;

    const unsigned published = ReadHandle();
    switch(m_link.Next(published))
    {
    case KatangaLink::IDLE:
        g_katangaState = KATANGA_WAITING;
        break;
    case KatangaLink::KEEP:
        break;
    case KatangaLink::DROP:
        Close();
        g_katangaState = KATANGA_WAITING;
        LsLog("Katanga: the game stopped publishing");
        break;
    case KatangaLink::OPEN:
    {
        if(m_failAt && now - m_failAt < 1000)
            break;
        // the game holds the mutex while it makes its texture again: not waited for (render thread), tried at the next reading
        const DWORD got = g_setupMutex ? WaitForSingleObject(g_setupMutex, 0) : WAIT_FAILED;
        if(got == WAIT_TIMEOUT)
            break;
        const bool ok = Open(device, published);
        if(got == WAIT_OBJECT_0 || got == WAIT_ABANDONED)
            ReleaseMutex(g_setupMutex);
        m_failAt       = ok ? 0 : now;
        g_katangaState = ok ? KATANGA_CONNECTED : KATANGA_FAILED;
        break;
    }
    }
    return m_shared != nullptr;
}

bool KatangaReceiver::CreateDrawObjects(ID3D11Device* device)
{
    if(m_ps)
        return true;
    winrt::com_ptr<ID3DBlob> vsb, psb;
    std::string              errors;
    if(FAILED(Helpers::CompileCached(kKatangaHlsl, sizeof(kKatangaHlsl) - 1, "Katanga", nullptr, "VSmain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, vsb, errors))
       || FAILED(Helpers::CompileCached(kKatangaHlsl, sizeof(kKatangaHlsl) - 1, "Katanga", nullptr, "PSmain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, psb, errors)))
    {
        LsLog("Katanga: shader not compiled: %s", errors.c_str());
        return false;
    }
    D3D11_BUFFER_DESC cbd {};
    cbd.ByteWidth      = 32;
    cbd.Usage          = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC sd {};
    sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD                               = D3D11_FLOAT32_MAX;
    if(FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, m_vs.put()))
       || FAILED(device->CreateBuffer(&cbd, nullptr, m_cb.put())) || FAILED(device->CreateSamplerState(&sd, m_sampler.put()))
       || FAILED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, m_ps.put())))
    {
        m_ps = nullptr;
        return false;
    }
    return true;
}

bool KatangaReceiver::Draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, float sdrWhite)
{
    if(!m_shared || !ctx || !target || !CreateDrawObjects(m_device.get()))
        return false;
    D3D11_TEXTURE2D_DESC td {};
    target->GetDesc(&td);
    winrt::com_ptr<ID3D11RenderTargetView> rtv;
    if(FAILED(m_device->CreateRenderTargetView(target, nullptr, rtv.put())))
        return false;

    if(m_keyed)
    {
        // WAIT_TIMEOUT and WAIT_ABANDONED are success codes: only S_OK gives the texture. When the game is writing it, the
        // previous picture is shown again.
        const HRESULT got = m_keyed->AcquireSync(0, 4);
        if(got == S_OK)
        {
            ctx->CopyResource(m_copy.get(), m_shared.get());
            m_keyed->ReleaseSync(0);
        }
        else if(got != (HRESULT)WAIT_TIMEOUT)
        {
            LsLog("Katanga: shared picture lost (0x%08X), opening it again", (unsigned)got);
            Close(); // opened again at the next reading of the handle
            return false;
        }
    }
    else
        ctx->CopyResource(m_copy.get(), m_shared.get());

    const bool         dstFloat  = IsFloat(td.Format);
    const KatangaColor color     = KatangaConversion(m_srcLinear, m_srcFloat, dstFloat || IsSrgb(td.Format), dstFloat, sdrWhite);
    const float        black[4]  = { 0.0f, 0.0f, 0.0f, 1.0f };
    const unsigned     eyeW      = g_katangaEyeW, eyeH = g_katangaEyeH;

    winrt::com_ptr<ID3D11RasterizerState> raster;
    ctx->RSGetState(raster.put());
    ctx->RSSetState(nullptr); // (the renderer's rasterizer state has a scissor rectangle of the screen size: it would cut the right eye)

    ID3D11RenderTargetView* targets[1] = { rtv.get() };
    ctx->OMSetRenderTargets(1, targets, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx->ClearRenderTargetView(rtv.get(), black);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_vs.get(), nullptr, 0);
    ctx->PSSetShader(m_ps.get(), nullptr, 0);
    ID3D11Buffer* cb = m_cb.get();
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* smp = m_sampler.get();
    ctx->PSSetSamplers(0, 1, &smp);
    ID3D11ShaderResourceView* srv = m_copySrv.get();
    ctx->PSSetShaderResources(0, 1, &srv);

    for(int eye = 0; eye < 2; eye++)
    {
        const KatangaRect        r = KatangaFit(eyeW, eyeH, td.Width, td.Height, eye);
        D3D11_MAPPED_SUBRESOURCE mapped {};
        if(FAILED(ctx->Map(m_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            continue;
        // half a texel kept inside each eye, so the two eyes never mix at the middle
        const float inset = 0.25f / (float)(eyeW ? eyeW : 1);
        const float v[8]  = { eye * 0.5f + inset, 0.5f - 2.0f * inset, color.white, 0.0f, color.decode ? 1.0f : 0.0f, color.encode ? 1.0f : 0.0f, 0.0f, 0.0f };
        memcpy(mapped.pData, v, sizeof(v));
        ctx->Unmap(m_cb.get(), 0);
        D3D11_VIEWPORT vp = { r.x, r.y, r.w, r.h, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->Draw(3, 0);
    }

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
    ID3D11RenderTargetView* nullRtv = nullptr;
    ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    ID3D11Buffer* nullCb = nullptr;
    ctx->PSSetConstantBuffers(0, 1, &nullCb);
    ctx->RSSetState(raster.get());
    return true;
}

// ---- self test --------------------------------------------------------------------------------------------------------------
namespace
{
struct TestLog
{
    FILE* f { nullptr };
    int   failed { 0 };
    void  Line(const char* text)
    {
        if(f)
        {
            fprintf(f, "%s\n", text);
            fflush(f);
        }
    }
    void Check(bool ok, const char* what)
    {
        char line[256];
        snprintf(line, sizeof(line), "[%s] %s", ok ? "OK" : "FAIL", what);
        Line(line);
        if(!ok)
            failed++;
    }
};

// plays the game: a shared texture, left eye and right eye of one colour each
struct FakeGame
{
    winrt::com_ptr<ID3D11Device>        dev;
    winrt::com_ptr<ID3D11DeviceContext> ctx;
    winrt::com_ptr<ID3D11Texture2D>     tex;
    unsigned                            handle { 0 };

    bool Make(unsigned eyeW, unsigned eyeH, uint32_t left, uint32_t right)
    {
        const unsigned        w = eyeW * 2;
        std::vector<uint32_t> px((size_t)w * eyeH);
        for(unsigned y = 0; y < eyeH; y++)
            for(unsigned x = 0; x < w; x++)
                px[(size_t)y * w + x] = x < eyeW ? left : right;
        D3D11_TEXTURE2D_DESC d {};
        d.Width            = w;
        d.Height           = eyeH;
        d.MipLevels        = 1;
        d.ArraySize        = 1;
        d.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags        = D3D11_RESOURCE_MISC_SHARED;
        D3D11_SUBRESOURCE_DATA data { px.data(), w * 4, 0 };
        tex = nullptr;
        if(FAILED(dev->CreateTexture2D(&d, &data, tex.put())))
            return false;
        auto   res = tex.as<IDXGIResource>();
        HANDLE h   = nullptr;
        if(FAILED(res->GetSharedHandle(&h)))
            return false;
        handle = (unsigned)(ULONG_PTR)h;
        // waits for the graphics card to have written it (another device reads it just after)
        D3D11_QUERY_DESC                qd { D3D11_QUERY_EVENT, 0 };
        winrt::com_ptr<ID3D11Query>     done;
        if(SUCCEEDED(dev->CreateQuery(&qd, done.put())))
        {
            ctx->End(done.get());
            ctx->Flush();
            for(int i = 0; i < 1000 && ctx->GetData(done.get(), nullptr, 0, 0) == S_FALSE; i++)
                Sleep(1);
        }
        else
            ctx->Flush();
        return true;
    }
};

// one pixel of the target read back, as floats (BGRA8 or RGBA16F)
bool ReadPixel(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* t, unsigned x, unsigned y, float rgb[3])
{
    D3D11_TEXTURE2D_DESC d {};
    t->GetDesc(&d);
    d.Usage          = D3D11_USAGE_STAGING;
    d.BindFlags      = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags      = 0;
    winrt::com_ptr<ID3D11Texture2D> s;
    if(FAILED(dev->CreateTexture2D(&d, nullptr, s.put())))
        return false;
    ctx->CopyResource(s.get(), t);
    D3D11_MAPPED_SUBRESOURCE m {};
    if(FAILED(ctx->Map(s.get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    const BYTE* row = static_cast<const BYTE*>(m.pData) + (size_t)y * m.RowPitch;
    if(d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
    {
        const uint16_t* h = reinterpret_cast<const uint16_t*>(row) + (size_t)x * 4;
        for(int i = 0; i < 3; i++)
        {
            // half float -> float (normal numbers and zero are enough here)
            const int e = (h[i] >> 10) & 31, mant = h[i] & 1023;
            rgb[i]      = e ? (float)ldexp(1.0 + mant / 1024.0, e - 15) * ((h[i] & 0x8000) ? -1.0f : 1.0f) : 0.0f;
        }
    }
    else
    {
        const BYTE* p = row + (size_t)x * 4;
        rgb[0] = p[2] / 255.0f, rgb[1] = p[1] / 255.0f, rgb[2] = p[0] / 255.0f;
    }
    ctx->Unmap(s.get(), 0);
    return true;
}

bool Near(const float c[3], float r, float g, float b)
{
    return fabsf(c[0] - r) < 0.02f && fabsf(c[1] - g) < 0.02f && fabsf(c[2] - b) < 0.02f;
}
// a game that protects its texture with a keyed mutex (what GeoVrExport does)
bool Paint(FakeGame& game, ID3D11Texture2D* tex, unsigned eyeW, unsigned eyeH, uint32_t left, uint32_t right)
{
    std::vector<uint32_t> px((size_t)eyeW * 2 * eyeH);
    for(unsigned y = 0; y < eyeH; y++)
        for(unsigned x = 0; x < eyeW * 2; x++)
            px[(size_t)y * eyeW * 2 + x] = x < eyeW ? left : right;
    game.ctx->UpdateSubresource(tex, 0, nullptr, px.data(), eyeW * 2 * 4, 0);
    game.ctx->Flush();
    return true;
}
} // namespace

int KatangaSelfTest()
{
    TestLog log;
    if(_wfopen_s(&log.f, Options::LogFile(L"katanga_selftest.txt").c_str(), L"w") != 0)
        log.f = nullptr;

    if(HANDLE other = OpenFileMappingW(FILE_MAP_READ, FALSE, kMapName))
    {
        CloseHandle(other);
        log.Line("[SKIP] a program is already publishing on Katanga: close it and run the test again");
        if(log.f)
            fclose(log.f);
        return 2;
    }

    FakeGame game;
    winrt::com_ptr<ID3D11Device>        dev;
    winrt::com_ptr<ID3D11DeviceContext> ctx;
    const bool devices =
        SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, game.dev.put(), nullptr, game.ctx.put()))
        && SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, dev.put(), nullptr, ctx.put()));
    log.Check(devices, "two Direct3D devices (game and Nbeam)");
    HANDLE    file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(unsigned), kMapName);
    unsigned* view = file ? static_cast<unsigned*>(MapViewOfFile(file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(unsigned))) : nullptr;
    log.Check(view != nullptr, "Katanga mapped file made");

    if(devices && view)
    {
        KatangaReceiver::CreateSetupMutex();
        KatangaReceiver rx;
        *view = 0;
        log.Check(!rx.Update(dev.get()), "nothing published: not connected");

        const uint32_t red = 0xff0000ffu, green = 0xff00ff00u, blue = 0xffff0000u; // (R8G8B8A8)
        log.Check(game.Make(64, 36, red, blue), "game picture made (64x36 per eye, left red, right blue)");
        *view = game.handle;
        Sleep(150);
        log.Check(rx.Update(dev.get()) && g_katangaState == KATANGA_CONNECTED && g_katangaEyeW == 64 && g_katangaEyeH == 36, "picture received through the shared handle");

        auto MakeTarget = [&](unsigned w, unsigned h, DXGI_FORMAT f)
        {
            D3D11_TEXTURE2D_DESC d {};
            d.Width = w, d.Height = h, d.MipLevels = 1, d.ArraySize = 1, d.Format = f, d.SampleDesc.Count = 1;
            d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            winrt::com_ptr<ID3D11Texture2D> t;
            dev->CreateTexture2D(&d, nullptr, t.put());
            return t;
        };
        float c[3] {};
        auto  t = MakeTarget(256, 72, DXGI_FORMAT_B8G8R8A8_UNORM);
        log.Check(rx.Draw(ctx.get(), t.get(), 1.0f), "picture drawn");
        log.Check(ReadPixel(dev.get(), ctx.get(), t.get(), 64, 36, c) && Near(c, 1, 0, 0), "left half = left eye (red)");
        log.Check(ReadPixel(dev.get(), ctx.get(), t.get(), 192, 36, c) && Near(c, 0, 0, 1), "right half = right eye (blue)");
        log.Check(ReadPixel(dev.get(), ctx.get(), t.get(), 127, 36, c) && Near(c, 1, 0, 0), "no mixing at the middle (left side)");
        log.Check(ReadPixel(dev.get(), ctx.get(), t.get(), 128, 36, c) && Near(c, 0, 0, 1), "no mixing at the middle (right side)");

        auto tall = MakeTarget(256, 96, DXGI_FORMAT_B8G8R8A8_UNORM);
        rx.Draw(ctx.get(), tall.get(), 1.0f);
        log.Check(ReadPixel(dev.get(), ctx.get(), tall.get(), 64, 4, c) && Near(c, 0, 0, 0), "other screen shape: black bar kept");
        log.Check(ReadPixel(dev.get(), ctx.get(), tall.get(), 192, 48, c) && Near(c, 0, 0, 1), "other screen shape: picture in the middle");

        auto hdr = MakeTarget(256, 72, DXGI_FORMAT_R16G16B16A16_FLOAT);
        rx.Draw(ctx.get(), hdr.get(), 2.0f);
        log.Check(ReadPixel(dev.get(), ctx.get(), hdr.get(), 64, 36, c) && Near(c, 2, 0, 0), "HDR target: linear values, SDR brightness applied");

        const unsigned first = game.handle;
        auto           keep  = game.tex; // (so the new texture cannot get the same handle)
        log.Check(game.Make(80, 45, green, green) && game.handle != first, "game changes resolution (new handle)");
        *view = game.handle;
        Sleep(150);
        rx.Update(dev.get());
        rx.Draw(ctx.get(), t.get(), 1.0f);
        log.Check(g_katangaEyeW == 80 && ReadPixel(dev.get(), ctx.get(), t.get(), 64, 36, c) && Near(c, 0, 1, 0), "new resolution followed");

        {
            D3D11_TEXTURE2D_DESC d {};
            d.Width = 128, d.Height = 36, d.MipLevels = 1, d.ArraySize = 1, d.Format = DXGI_FORMAT_R8G8B8A8_UNORM, d.SampleDesc.Count = 1;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
            winrt::com_ptr<ID3D11Texture2D> tex;
            HANDLE                          h = nullptr;
            bool made = SUCCEEDED(game.dev->CreateTexture2D(&d, nullptr, tex.put())) && SUCCEEDED(tex.as<IDXGIResource>()->GetSharedHandle(&h));
            winrt::com_ptr<IDXGIKeyedMutex> km = made ? tex.try_as<IDXGIKeyedMutex>() : nullptr;
            made = made && km && km->AcquireSync(0, 1000) == S_OK;
            if(made)
            {
                Paint(game, tex.get(), 64, 36, red, blue);
                made = km->ReleaseSync(0) == S_OK;
            }
            log.Check(made, "keyed mutex: game picture made");
            if(made)
            {
                *view = (unsigned)(ULONG_PTR)h;
                Sleep(150);
                log.Check(rx.Update(dev.get()) && g_katangaEyeW == 64, "keyed mutex: picture received");
                log.Check(rx.Draw(ctx.get(), t.get(), 1.0f) && ReadPixel(dev.get(), ctx.get(), t.get(), 64, 36, c) && Near(c, 1, 0, 0), "keyed mutex: picture read and given back");
                const bool held = km->AcquireSync(0, 1000) == S_OK;
                log.Check(held, "keyed mutex: the game gets it again");
                Paint(game, tex.get(), 64, 36, green, green);
                log.Check(rx.Draw(ctx.get(), t.get(), 1.0f) && ReadPixel(dev.get(), ctx.get(), t.get(), 64, 36, c) && Near(c, 1, 0, 0), "keyed mutex: while the game writes, the last picture stays");
                if(held)
                    km->ReleaseSync(0);
                log.Check(rx.Draw(ctx.get(), t.get(), 1.0f) && ReadPixel(dev.get(), ctx.get(), t.get(), 64, 36, c) && Near(c, 0, 1, 0), "keyed mutex: new picture once released");
            }
            game.tex = nullptr;

            UnmapViewOfFile(view);
            CloseHandle(file);
            view = nullptr;
            file = nullptr;
        }
        Sleep(150);
        log.Check(!rx.Update(dev.get()) && g_katangaState == KATANGA_WAITING, "game closed: disconnected");
    }
    if(view)
        UnmapViewOfFile(view);
    if(file)
        CloseHandle(file);

    log.Line(log.failed ? "RESULT: FAILED" : "RESULT: ALL PASSED");
    if(log.f)
        fclose(log.f);
    return log.failed ? 1 : 0;
}

} // namespace Nbeam
