/*
Nbeam 3D Vision: shader effect overlay -- Katanga source (decisions only, no Windows: tested by Tests/test_katanga.cpp)
MIT License
*/

#pragma once

#include <atomic>

namespace Nbeam
{

// what the 3D panel shows about the Katanga source
enum KatangaState : int
{
    KATANGA_WAITING   = 0, // no picture published: the captured window is shown in 2D
    KATANGA_CONNECTED = 1,
    KATANGA_FAILED    = 2  // a picture is published but cannot be opened (other graphics card, format not handled)
};
inline std::atomic<int>      g_katangaState { KATANGA_WAITING };
inline std::atomic<unsigned> g_katangaEyeW { 0 }, g_katangaEyeH { 0 }; // size of one eye of the published picture

// The 4 bytes of "Local\KatangaMappedFile" are the handle of the shared texture (0 = none). What to do with what was just read:
struct KatangaLink
{
    enum Action
    {
        IDLE, // nothing published, nothing open
        KEEP,    // same picture as the one open
        OPEN,    // new or changed handle: open it
        DROP     // the game left: close the one open
    };
    unsigned handle { 0 }; // handle of the texture open (0 = none)

    Action Next(unsigned published) const
    {
        if(published == 0)
            return handle ? DROP : IDLE;
        return published == handle ? KEEP : OPEN;
    }
};

// Colour conversion from the published picture to the 3D source picture of Nbeam
struct KatangaColor
{
    bool  decode { false }; // sRGB values -> linear
    bool  encode { false }; // linear -> sRGB values
    float white { 1.0f };   // multiplier (Windows "SDR content brightness" when Nbeam works in HDR)
};

// srcLinear: what the shader reads is already linear (sRGB view or float picture); srcFloat: float (HDR) picture;
// dstLinear: the target takes linear values (float or sRGB target); dstFloat: float target (scRGB, 1.0 = 80 nits)
inline KatangaColor KatangaConversion(bool srcLinear, bool srcFloat, bool dstLinear, bool dstFloat, float sdrWhite)
{
    KatangaColor c;
    c.decode = !srcLinear && dstLinear;
    c.encode = srcLinear && !dstLinear;
    c.white  = (dstFloat && !srcFloat && sdrWhite > 0.0f) ? sdrWhite : 1.0f;
    return c;
}

// Where one eye goes in its half of the target: whole, centred, aspect ratio kept (black bars if needed)
struct KatangaRect
{
    float x { 0 }, y { 0 }, w { 0 }, h { 0 };
};

inline KatangaRect KatangaFit(unsigned eyeW, unsigned eyeH, unsigned dstW, unsigned dstH, int eye)
{
    KatangaRect r;
    if(!eyeW || !eyeH || dstW < 2 || !dstH)
        return r;
    const float half = (float)(dstW / 2), dh = (float)dstH;
    const float kx = half / (float)eyeW, ky = dh / (float)eyeH;
    const float k  = kx < ky ? kx : ky;
    r.w            = (float)(int)((float)eyeW * k + 0.5f);
    r.h            = (float)(int)((float)eyeH * k + 0.5f);
    r.x            = (eye ? half : 0.0f) + (float)(int)((half - r.w) * 0.5f);
    r.y            = (float)(int)((dh - r.h) * 0.5f);
    return r;
}

} // namespace Nbeam
