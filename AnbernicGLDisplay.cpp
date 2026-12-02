#include "AnbernicGLDisplay.h"

#if defined(DEKI_CAPABILITY_OPENGL) && defined(__linux__) && !defined(DEKI_EDITOR)

#include <algorithm>
#include <ctime>

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <deki/LogSystem.h>
#include "AnbernicProfile.h"

namespace DekiAnbernic
{

namespace
{

using EGLint = int32_t;
using EGLBoolean = unsigned int;
using EGLenum = unsigned int;

constexpr EGLint kEglNone = 0x3038;
constexpr EGLint kEglAlphaSize = 0x3021;
constexpr EGLint kEglBlueSize = 0x3022;
constexpr EGLint kEglGreenSize = 0x3023;
constexpr EGLint kEglRedSize = 0x3024;
constexpr EGLint kEglDepthSize = 0x3025;
constexpr EGLint kEglSurfaceType = 0x3033;
constexpr EGLint kEglRenderableType = 0x3040;
constexpr EGLint kEglVendor = 0x3053;
constexpr EGLint kEglContextClientVersion = 0x3098;
constexpr EGLint kEglWindowBit = 0x0004;
constexpr EGLint kEglOpenGLES3Bit = 0x0040;
constexpr EGLenum kEglOpenGLESApi = 0x30A0;

// The driver's entry points. One display opens it, once; it is never closed,
// as GPU drivers do not take being unloaded well.
struct Egl
{
    void* lib = nullptr;
    void* (*getProcAddress)(const char*) = nullptr;
    void* (*getDisplay)(void*) = nullptr;
    EGLBoolean (*initialize)(void*, EGLint*, EGLint*) = nullptr;
    EGLBoolean (*bindApi)(EGLenum) = nullptr;
    EGLBoolean (*chooseConfig)(void*, const EGLint*, void**, EGLint, EGLint*) = nullptr;
    void* (*createWindowSurface)(void*, void*, void*, const EGLint*) = nullptr;
    void* (*createContext)(void*, void*, void*, const EGLint*) = nullptr;
    EGLBoolean (*makeCurrent)(void*, void*, void*, void*) = nullptr;
    void* (*getCurrentContext)() = nullptr;
    EGLBoolean (*swapBuffers)(void*, void*) = nullptr;
    EGLBoolean (*swapInterval)(void*, EGLint) = nullptr;
    EGLBoolean (*destroySurface)(void*, void*) = nullptr;
    EGLBoolean (*destroyContext)(void*, void*) = nullptr;
    EGLBoolean (*terminate)(void*) = nullptr;
    EGLint (*getError)() = nullptr;
    const char* (*queryString)(void*, EGLint) = nullptr;
};
Egl s_Egl;

template <typename F>
bool Find(F& out, const char* name)
{
    out = reinterpret_cast<F>(dlsym(s_Egl.lib, name));
    return out != nullptr;
}

bool OpenEgl()
{
    if (s_Egl.lib)
    {
        return true;
    }
    for (const char* path : { "/usr/lib/libmali.so", "/usr/lib/libmali.so.0", "libmali.so" })
    {
        s_Egl.lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (s_Egl.lib)
        {
            break;
        }
    }
    if (!s_Egl.lib)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: no GPU driver (libmali.so): %s", dlerror());
        return false;
    }
    const bool found =
        Find(s_Egl.getProcAddress, "eglGetProcAddress") && Find(s_Egl.getDisplay, "eglGetDisplay") &&
        Find(s_Egl.initialize, "eglInitialize") && Find(s_Egl.bindApi, "eglBindAPI") &&
        Find(s_Egl.chooseConfig, "eglChooseConfig") && Find(s_Egl.createWindowSurface, "eglCreateWindowSurface") &&
        Find(s_Egl.createContext, "eglCreateContext") && Find(s_Egl.makeCurrent, "eglMakeCurrent") &&
        Find(s_Egl.getCurrentContext, "eglGetCurrentContext") && Find(s_Egl.swapBuffers, "eglSwapBuffers") &&
        Find(s_Egl.swapInterval, "eglSwapInterval") && Find(s_Egl.destroySurface, "eglDestroySurface") &&
        Find(s_Egl.destroyContext, "eglDestroyContext") && Find(s_Egl.terminate, "eglTerminate") &&
        Find(s_Egl.getError, "eglGetError") && Find(s_Egl.queryString, "eglQueryString");
    if (!found)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: the GPU driver lacks EGL entry points");
        return false;
    }
    return true;
}

// A GL function: eglGetProcAddress need not answer for core functions before
// EGL 1.5, and the Mali's library exports them all.
void* LoadGL(const char* name)
{
    void* f = dlsym(s_Egl.lib, name);
    return f ? f : s_Egl.getProcAddress(name);
}

uint64_t NowUs()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000u + static_cast<uint64_t>(t.tv_nsec) / 1000u;
}

}  // namespace

AnbernicGLDisplay::~AnbernicGLDisplay()
{
    Shutdown();
}

bool AnbernicGLDisplay::Initialize(int32_t width, int32_t height)
{
    if (m_Presenter)
    {
        return true;
    }
    m_Width = width;
    m_Height = height;

    m_Fd = open("/dev/fb0", O_RDWR);
    if (m_Fd < 0)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: cannot open /dev/fb0");
        return false;
    }
    if (!m_Mode.Set(m_Fd, m_PanelWidth, m_PanelHeight, "AnbernicGLDisplay") || !StartEgl())
    {
        Shutdown();
        return false;
    }

    DekiGL::GLContext::Host host;
    host.load = LoadGL;
    host.makeCurrent = [](void* user)
    {
        auto* self = static_cast<AnbernicGLDisplay*>(user);
        return s_Egl.getCurrentContext() == self->m_EglContext ||
               s_Egl.makeCurrent(self->m_EglDisplay, self->m_EglSurface, self->m_EglSurface, self->m_EglContext) != 0;
    };
    host.user = this;
    host.isES = true;
    // A context sharing the screen's, on another thread with no surface
    // (EGL_KHR_surfaceless_context, which the Mali-G31's EGL has): deki-3d
    // compiles programs in it while the game draws.
    host.startWorker = [](void* user) -> void*
    {
        auto* self = static_cast<AnbernicGLDisplay*>(user);
        s_Egl.bindApi(kEglOpenGLESApi);
        const EGLint attributes[] = { kEglContextClientVersion, 3, kEglNone };
        void* context = s_Egl.createContext(self->m_EglDisplay, self->m_EglConfig, self->m_EglContext, attributes);
        if (!context)
        {
            return nullptr;
        }
        if (!s_Egl.makeCurrent(self->m_EglDisplay, nullptr, nullptr, context))
        {
            s_Egl.destroyContext(self->m_EglDisplay, context);
            return nullptr;
        }
        return context;
    };
    host.endWorker = [](void* user, void* worker)
    {
        auto* self = static_cast<AnbernicGLDisplay*>(user);
        s_Egl.makeCurrent(self->m_EglDisplay, nullptr, nullptr, nullptr);
        s_Egl.destroyContext(self->m_EglDisplay, worker);
    };
    std::unique_ptr<DekiGL::GLContext> adopted = DekiGL::GLContext::Adopt(host);
    m_Context = std::move(adopted);

    DekiGL::GLPresenter::Window window;
    window.swap = [](void* user) { static_cast<AnbernicGLDisplay*>(user)->Swap(); };
    window.drawableSize = [](void* user, int* w, int* h)
    {
        auto* self = static_cast<AnbernicGLDisplay*>(user);
        *w = self->m_PanelWidth;
        *h = self->m_PanelHeight;
    };
    window.user = this;
    m_Presenter = m_Context ? DekiGL::GLPresenter::Create(m_Context, window) : nullptr;
    if (!m_Presenter)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: the GPU came up but cannot present; drawing on the CPU instead");
        Shutdown();
        return false;
    }
    m_Presenter->SetDraws2D(m_Draw2DOnGpu);
    MeasureRefresh();

    [[maybe_unused]] const DekiGL::GL& gl = m_Context->Functions();
    DEKI_LOG_INFO("AnbernicGLDisplay: %s, %s; screen %dx%d on a %dx%d panel, 2D drawn on the %s",
                  reinterpret_cast<const char*>(gl.GetString(0x1F01)),
                  reinterpret_cast<const char*>(gl.GetString(0x1F02)), static_cast<int>(width),
                  static_cast<int>(height), static_cast<int>(m_PanelWidth), static_cast<int>(m_PanelHeight),
                  m_Draw2DOnGpu ? "GPU" : "CPU");
    return true;
}

bool AnbernicGLDisplay::StartEgl()
{
    if (!OpenEgl())
    {
        return false;
    }
    m_EglDisplay = s_Egl.getDisplay(nullptr);
    EGLint major = 0;
    EGLint minor = 0;
    if (!m_EglDisplay || !s_Egl.initialize(m_EglDisplay, &major, &minor))
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: EGL did not start (error 0x%x)", s_Egl.getError());
        m_EglDisplay = nullptr;
        return false;
    }
    s_Egl.bindApi(kEglOpenGLESApi);

    // The window draws only the finished frame: depth lives in the
    // presenter's own framebuffer. Only 8888 configs reach a window here.
    const EGLint attributes[] = { kEglSurfaceType,
                                  kEglWindowBit,
                                  kEglRenderableType,
                                  kEglOpenGLES3Bit,
                                  kEglRedSize,
                                  8,
                                  kEglGreenSize,
                                  8,
                                  kEglBlueSize,
                                  8,
                                  kEglAlphaSize,
                                  8,
                                  kEglDepthSize,
                                  0,
                                  kEglNone };
    void* config = nullptr;
    EGLint configs = 0;
    if (!s_Egl.chooseConfig(m_EglDisplay, attributes, &config, 1, &configs) || configs < 1)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: %s EGL %d.%d offers no window for OpenGL ES 3 at 32 bits a pixel",
                         s_Egl.queryString(m_EglDisplay, kEglVendor), static_cast<int>(major), static_cast<int>(minor));
        return false;
    }
    m_Window = { static_cast<unsigned short>(m_PanelWidth), static_cast<unsigned short>(m_PanelHeight) };
    m_EglSurface = s_Egl.createWindowSurface(m_EglDisplay, config, &m_Window, nullptr);
    if (!m_EglSurface)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: no window surface (error 0x%x)", s_Egl.getError());
        return false;
    }
    const EGLint contextAttributes[] = { kEglContextClientVersion, 3, kEglNone };
    m_EglConfig = config;
    m_EglContext = s_Egl.createContext(m_EglDisplay, config, nullptr, contextAttributes);
    if (!m_EglContext || !s_Egl.makeCurrent(m_EglDisplay, m_EglSurface, m_EglSurface, m_EglContext))
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: no OpenGL ES 3 context (error 0x%x)", s_Egl.getError());
        return false;
    }
    s_Egl.swapInterval(m_EglDisplay, static_cast<EGLint>(m_SwapInterval));
    return true;
}

void AnbernicGLDisplay::MeasureRefresh()
{
    // A swap waits for the panel's next refresh, so swaps back to back finish
    // a refresh apart. The middle of the gaps is the period; the driver
    // queues the first frames, which only shortens a gap or two.
    const DekiGL::GL& gl = m_Context->Functions();
    constexpr int kSwaps = 12;
    uint64_t done[kSwaps];
    for (int i = 0; i < kSwaps; ++i)
    {
        gl.BindFramebuffer(0x8D40, 0);  // GL_FRAMEBUFFER, the window's
        gl.Viewport(0, 0, m_PanelWidth, m_PanelHeight);
        gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        gl.Clear(0x4000);  // GL_COLOR_BUFFER_BIT
        s_Egl.swapBuffers(m_EglDisplay, m_EglSurface);
        done[i] = NowUs();
    }
    uint64_t gaps[kSwaps - 1];
    for (int i = 1; i < kSwaps; ++i)
    {
        gaps[i - 1] = done[i] - done[i - 1];
    }
    std::sort(gaps, gaps + kSwaps - 1);
    const uint64_t period = gaps[(kSwaps - 1) / 2];

    // A panel refreshes between 30 and 120 times a second. Gaps outside that
    // mean swaps do not wait for it, and the clock alone paces the game.
    if (period < 8000 || period > 34000)
    {
        DEKI_LOG_WARNING("AnbernicGLDisplay: swaps do not wait for the panel's refresh (%u us apart), so the game is "
                         "paced by its clock alone",
                         static_cast<unsigned>(period));
        m_RefreshUs = 0;
        return;
    }
    m_RefreshUs = static_cast<uint32_t>(period);
    DEKI_LOG_INFO("AnbernicGLDisplay: panel refreshes every %u us (%.2f Hz); frames are paced to it",
                  static_cast<unsigned>(m_RefreshUs), 1000000.0 / m_RefreshUs);
}

void AnbernicGLDisplay::Swap()
{
    s_Egl.swapBuffers(m_EglDisplay, m_EglSurface);
    const uint64_t shownUs = NowUs();
    ProfileShown(m_Presents, shownUs);
    m_FrameShownAtUs.store(shownUs, std::memory_order_relaxed);
    m_FramesShown.fetch_add(1, std::memory_order_release);
}

void AnbernicGLDisplay::Shutdown()
{
    // The presenter first, while its context is still there to free in; then
    // whoever still holds the context learns it is gone.
    m_Presenter.reset();
    if (m_Context)
    {
        m_Context->MarkLost();
        m_Context.reset();
    }
    if (m_EglDisplay)
    {
        s_Egl.makeCurrent(m_EglDisplay, nullptr, nullptr, nullptr);
        if (m_EglContext)
        {
            s_Egl.destroyContext(m_EglDisplay, m_EglContext);
        }
        if (m_EglSurface)
        {
            s_Egl.destroySurface(m_EglDisplay, m_EglSurface);
        }
        s_Egl.terminate(m_EglDisplay);
    }
    m_EglContext = nullptr;
    m_EglSurface = nullptr;
    m_EglDisplay = nullptr;
    if (m_Fd >= 0)
    {
        // A black screen in the firmware's own mode, which its menu draws in.
        ClearFramebuffer(m_Fd);
        m_Mode.Restore(m_Fd);
        close(m_Fd);
        m_Fd = -1;
    }
}

void AnbernicGLDisplay::Present(const uint8_t* framebuffer, int width, int height, Deki::ColorFormat format)
{
    if (m_Presenter)
    {
        ProfileFrame(++m_Presents);
        m_Presenter->Present(framebuffer, width, height, format);
    }
}

void AnbernicGLDisplay::SetRefreshesPerFrame(uint32_t refreshes)
{
    const uint32_t interval = std::max<uint32_t>(1u, refreshes);
    if (interval != m_SwapInterval && m_EglDisplay)
    {
        m_SwapInterval = interval;
        s_Egl.swapInterval(m_EglDisplay, static_cast<EGLint>(interval));
    }
}

bool AnbernicGLDisplay::GetFramesShown(uint64_t* frames, uint64_t* lastShownUs) const
{
    if (frames)
    {
        *frames = m_FramesShown.load(std::memory_order_acquire);
    }
    if (lastShownUs)
    {
        *lastShownUs = m_FrameShownAtUs.load(std::memory_order_relaxed);
    }
    return m_Presenter != nullptr;
}

void AnbernicGLDisplay::GetDisplaySize(int32_t* width, int32_t* height) const
{
    if (width)
    {
        *width = m_Width;
    }
    if (height)
    {
        *height = m_Height;
    }
}

}  // namespace DekiAnbernic

#endif
