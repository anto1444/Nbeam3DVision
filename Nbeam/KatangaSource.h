/*
Nbeam 3D Vision: shader effect overlay -- Katanga source
The game (geo-11, wiz3D... set to their Katanga output) publishes both eyes side by side in a shared Direct3D 11 texture whose
handle is written in "Local\KatangaMappedFile". Nbeam reads it the way the Katanga VR viewer does (bo3b/katanga).
MIT License
*/

#pragma once

#include "KatangaLink.h"
#include <d3d11.h>
#include <string>

namespace Nbeam
{

class KatangaReceiver
{
public:
    // "KatangaSetupMutex": made by the viewer side, before the game starts (kept until Nbeam closes)
    static void CreateSetupMutex();

    ~KatangaReceiver() { Reset(); }
    void Reset();

    // true when a published picture is open on this device (the handle is read again every 100 ms)
    bool Update(ID3D11Device* device);

    // draws the open picture in `target` (both eyes side by side, each fitted whole in its half); false if it cannot
    bool Draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, float sdrWhite);

private:
    static unsigned ReadHandle();
    bool            Open(ID3D11Device* device, unsigned handle);
    void            Close();
    bool            CreateDrawObjects(ID3D11Device* device);

    KatangaLink                              m_link;
    unsigned long long                       m_readAt { 0 };
    unsigned long long                       m_failAt { 0 };
    winrt::com_ptr<ID3D11Device>             m_device;
    winrt::com_ptr<ID3D11Texture2D>          m_shared;
    winrt::com_ptr<IDXGIKeyedMutex>          m_keyed; // only when the publisher protects its texture (GeoVrExport does, geo-11 does not)
    winrt::com_ptr<ID3D11Texture2D>          m_copy;
    winrt::com_ptr<ID3D11ShaderResourceView> m_copySrv;
    bool                                     m_srcLinear { false };
    bool                                     m_srcFloat { false };
    winrt::com_ptr<ID3D11VertexShader>       m_vs;
    winrt::com_ptr<ID3D11PixelShader>        m_ps;
    winrt::com_ptr<ID3D11Buffer>             m_cb;
    winrt::com_ptr<ID3D11SamplerState>       m_sampler;
};

// "/katangatest": publishes a test picture like a game would, receives it and checks the pixels (no window). The result is
// written to log\katanga_selftest.txt; returns 0 when everything passed.
int KatangaSelfTest();

} // namespace Nbeam
