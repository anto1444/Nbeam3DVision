/*
Nbeam 3D Vision: shader effect overlay
Copyright (C) 2025 mausimus (mausimus.net)
https://github.com/mausimus/ShaderBeam
MIT License
*/

#pragma once

#include "Common.h"
#include "Watcher.h"
#include "KatangaSource.h"

namespace Nbeam
{

class CaptureBase
{
public:
    // device is the device to capture using
    // frame & context are in device used to process
    CaptureBase(Watcher& watcher, const Options& options);
    void Start(winrt::com_ptr<IDXGIDevice> captureDevice, winrt::com_ptr<ID3D11DeviceContext> outputContext);
    void BenchmarkCopy(const winrt::com_ptr<ID3D11Texture2D>& outputTexture);
    void Stop();
    bool Poll(const winrt::com_ptr<ID3D11Texture2D>& outputTexture);

    virtual bool IsSupported()           = 0;
    virtual bool SupportsWindowCapture() = 0;
    // how long ago (ms) the frame returned by the last successful Poll was made (composed by Windows); -1 = unknown
    double LastFrameAgeMs() const { return m_lastFrameAgeMs; }

    const char* m_name;

protected:
    Watcher&                    m_watcher;
    const Options&              m_options;
    volatile bool               m_stopping { false };
    double                      m_lastFrameAgeMs { -1.0 };
    winrt::com_ptr<IDXGIDevice> m_captureDevice;

    virtual void InternalStart()                                                    = 0;
    virtual bool InternalPoll(const winrt::com_ptr<ID3D11Texture2D>& outputTexture) = 0;
    virtual void InternalStop()                                                     = 0;

    // srcX / srcY: top left corner of the part of the frame to take (window capture: the game only, without the title bar and the borders)
    void CopyToOutput(const winrt::com_ptr<ID3D11Texture2D>& capturedFrame, int width, int height, const winrt::com_ptr<ID3D11Texture2D>& outputTexture, int srcX = 0, int srcY = 0);

private:
    winrt::com_ptr<ID3D11DeviceContext> m_outputContext;

    // for copying between devices
    winrt::com_ptr<ID3D11Device>        m_stagingDevice;
    winrt::com_ptr<ID3D11DeviceContext> m_stagingContext;
    winrt::com_ptr<ID3D11Texture2D>     m_stagingFrame;
    bool                                m_stagingCopyRequired { false };
    int                                 m_windowX { 0 };
    int                                 m_windowY { 0 };

    void CopyTrimToOutputSize(ID3D11DeviceContext* context, ID3D11Texture2D* output, ID3D11Texture2D* source, int width, int height, int srcX, int srcY);
    void CopyStagingToOutput(const winrt::com_ptr<ID3D11Texture2D>& outputTexture);

    // Katanga source: the captured window gives the rhythm (one frame each time the game presents), the picture is the one the game publishes
    KatangaReceiver                 m_katanga;
    winrt::com_ptr<ID3D11Texture2D> m_katangaMono; // nothing published: the window in 2D, the same for both eyes
    bool CopyKatanga(const winrt::com_ptr<ID3D11Texture2D>& capturedFrame, int width, int height, const winrt::com_ptr<ID3D11Texture2D>& outputTexture, int srcX, int srcY);
};

} // namespace Nbeam