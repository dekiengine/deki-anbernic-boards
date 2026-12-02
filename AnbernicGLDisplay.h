#pragma once

// The handheld's screen drawn by its GPU (a Mali-G31 on the H700) through
// deki-rendering's GLPresenter: the frame is built on the GPU from the 2D
// renderer's blits and anything that draws into it directly (deki-3d's
// meshes, the 2D light), scaled up by whole pixels and shown with a swap.
//
// The stock firmware's driver is /usr/lib/libmali.so, built for the Linux
// framebuffer: it offers window surfaces only while the framebuffer is at 32
// bits a pixel, so the mode is set first (FramebufferMode) and put back when
// the game quits. Opened by its path, because the libEGL.so.1 the system finds
// first is Mesa's, which cannot drive this GPU.
//
// Built only where the platform has OpenGL (DEKI_CAPABILITY_OPENGL), on the
// device. AnbernicDisplay, drawn on the CPU, is the display everywhere else
// and the fallback when this one does not come up.

#if defined(DEKI_CAPABILITY_OPENGL) && defined(__linux__) && !defined(DEKI_EDITOR)

#include <deki/Engine.h>  // ColorFormat
#include <deki/providers/IDisplay.h>

#include <atomic>
#include <cstdint>
#include <memory>

#include "AnbernicFramebuffer.h"
#include "deki-rendering/GLApi.h"
#include "deki-rendering/GLPresenter.h"

namespace DekiAnbernic
{

class AnbernicGLDisplay : public Deki::IDisplay
{
public:
    AnbernicGLDisplay() = default;
    ~AnbernicGLDisplay() override;

    /// The panel's size in pixels, which the framebuffer is set to. Set before Initialize.
    void SetPanelSize(int32_t width, int32_t height)
    {
        m_PanelWidth = width;
        m_PanelHeight = height;
    }
    /// Whether the presenter draws the 2D too (GLPresenter::SetDraws2D).
    /// Set before Initialize; on by default.
    void SetDraw2DOnGpu(bool draw) { m_Draw2DOnGpu = draw; }

    // IDisplay. width x height is the game's screen, scaled up to the panel.
    // False when the GPU does not come up; everything is put back as it was.
    bool Initialize(int32_t width, int32_t height) override;
    void Shutdown() override;
    void Present(const uint8_t* framebuffer, int width, int height, Deki::ColorFormat format) override;
    void GetDisplaySize(int32_t* width, int32_t* height) const override;
    // RGB565A8 whatever the platform's screen format: the frame buffer must
    // keep coverage for the presenter to compose it in layers.
    Deki::ColorFormat GetColorFormat() const override { return Deki::ColorFormat::RGB565A8; }
    bool IsInitialized() const override { return m_Presenter != nullptr; }
    void RequestFullRefresh() override {}
    bool ProcessEvents() override { return true; }
    /// Measured at Initialize from swaps back to back: a swap waits for the
    /// panel's refresh, so the panel sets the pace.
    uint32_t GetRefreshPeriodUs() const override { return m_RefreshUs; }
    /// Each swap waits this many refreshes.
    void SetRefreshesPerFrame(uint32_t refreshes) override;
    /// Counted as each swap returns.
    bool GetFramesShown(uint64_t* frames, uint64_t* lastShownUs) const override;

    // Overlays are not used: nothing in the engine creates one.
    void* CreateUIOverlay(int32_t, int32_t) override { return nullptr; }
    bool UpdateUIOverlay(void*, int32_t, int32_t, int32_t, int32_t, const uint32_t*) override { return false; }
    bool UpdateUIOverlayRGB565A8(void*, int32_t, int32_t, int32_t, int32_t, const uint8_t*) override { return false; }
    void DestroyUIOverlay(void*) override {}
    void SetActiveUIOverlay(void*) override {}
    void ClearActiveUIOverlay() override {}

private:
    // The window the Mali's framebuffer backend draws into: its fbdev_window.
    // It must outlive the surface made over it.
    struct FbdevWindow
    {
        unsigned short width;
        unsigned short height;
    };

    // Brings EGL up over the framebuffer. False, with the reason logged.
    bool StartEgl();
    // Times swaps of black frames to find the panel's refresh period.
    void MeasureRefresh();
    void Swap();

    int m_Fd = -1;
    FramebufferMode m_Mode;  // the firmware's, put back at Shutdown
    int32_t m_PanelWidth = 640;
    int32_t m_PanelHeight = 480;
    int32_t m_Width = 0;  // the game's screen
    int32_t m_Height = 0;
    bool m_Draw2DOnGpu = true;

    void* m_EglDisplay = nullptr;
    void* m_EglSurface = nullptr;
    void* m_EglContext = nullptr;
    void* m_EglConfig = nullptr;  // the screen's, for a context sharing it
    FbdevWindow m_Window{};
    std::shared_ptr<DekiGL::GLContext> m_Context;
    std::unique_ptr<DekiGL::GLPresenter> m_Presenter;

    uint32_t m_RefreshUs = 0;  // 0 when swaps do not wait for the panel
    uint32_t m_SwapInterval = 1;
    uint64_t m_Presents = 0;
    std::atomic<uint64_t> m_FramesShown{ 0 };
    std::atomic<uint64_t> m_FrameShownAtUs{ 0 };
};

}  // namespace DekiAnbernic

#endif
