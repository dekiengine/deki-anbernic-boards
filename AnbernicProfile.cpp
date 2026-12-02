#include "AnbernicProfile.h"

// The report reads the device's clock and deki-rendering's profiler, which a
// game has; the editor and other hosts compile an empty one.
#if defined(__linux__) && !defined(DEKI_EDITOR)

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#include <unistd.h>

#include <deki/Engine.h>
#include <deki/LogSystem.h>
#include <deki/Object.h>
#include <deki/Scene.h>
#include <deki/SceneSystem.h>
#include <deki/Time.h>
#include <deki/providers/IDisplay.h>
#include <deki/reflection/ComponentRegistry.h>
#include "AnbernicDisplay.h"
#include "CameraComponent.h"  // from deki-rendering
#include "RenderProfiler.h"   // from deki-rendering
#include "DevTweaks.h"         // from deki-rendering

namespace DekiAnbernic
{

namespace
{
constexpr uint64_t kWindowUs = 2000000;
constexpr size_t kItemsShown = 10;
constexpr size_t kPathsShown = 6;
constexpr size_t kObjectsShown = 8;

// The CPU display, whose own thread copies frames to the panel; null on the GPU.
AnbernicDisplay* s_Copier = nullptr;
bool s_On = false;
uint64_t s_WindowStartUs = 0;
uint64_t s_LastFrameUs = 0;
uint32_t s_Frames = 0;
uint64_t s_FrameUs = 0;
uint64_t s_LongestUs = 0;
uint32_t s_UpdateMs = 0;
uint32_t s_RenderMs = 0;
uint32_t s_PresentMs = 0;

// The per-frame trace, when "profile" says "trace".
std::FILE* s_Trace = nullptr;
std::mutex s_TraceMutex;
int32_t s_ScreenW = 0;
int32_t s_ScreenH = 0;

// The scene's camera, found as the render system finds it.
const DekiRendering::CameraComponent* FindCamera()
{
    const Deki::Scene* scene = Deki::Engine::GetInstance().GetSceneSystem().GetRootScene();
    if (!scene)
    {
        return nullptr;
    }
    for (Deki::Object* obj : scene->GetObjects())
    {
        Deki::Object* holder = Deki::FindInSubtree(
            obj, [](Deki::Object* o) { return o->GetComponent<DekiRendering::CameraComponent>() != nullptr; });
        if (holder)
        {
            return holder->GetComponent<DekiRendering::CameraComponent>();
        }
    }
    return nullptr;
}

const char* ItemName(const DekiRendering::RenderProfiler::Entry& e)
{
    namespace Profiler = DekiRendering::RenderProfiler;
    if (e.typeId == Profiler::kClear)
    {
        return "Clear";
    }
    if (e.name)
    {
        return e.name;
    }
    if (const Deki::ComponentMeta* meta = Deki::ComponentRegistry::Instance().GetMeta(e.typeId))
    {
        return meta->name;
    }
    return "?";
}

void Report(uint64_t windowUs)
{
    namespace Profiler = DekiRendering::RenderProfiler;
    const std::vector<Profiler::PathEntry> paths = Profiler::TakePaths();
    const std::vector<Profiler::ObjectEntry> objects = Profiler::TakeObjects();
    uint32_t gpuFrames = 0;
    const std::vector<Profiler::GpuEntry> gpu = Profiler::TakeGpu(gpuFrames);
    uint32_t renderFrames = 0;
    const std::vector<Profiler::Entry> items = Profiler::Take(renderFrames);

    const double frames = s_Frames > 0 ? s_Frames : 1;
    DEKI_LOG_INFO("Profile: %u frames in %.2f s (%.1f a second), %.2f ms apart on average, the longest %.2f ms; "
                  "the engine's update %.1f, render %.1f, present %.1f ms (in whole ms, averaged)",
                  static_cast<unsigned>(s_Frames), windowUs / 1e6, s_Frames * 1e6 / windowUs,
                  s_FrameUs / frames / 1000.0, s_LongestUs / 1000.0, s_UpdateMs / frames, s_RenderMs / frames,
                  s_PresentMs / frames);
    if (s_Copier)
    {
        uint32_t draws = 0;
        const uint64_t drawUs = s_Copier->TakeDrawUs(&draws);
        DEKI_LOG_INFO("Profile: the display's thread copied %u frames to the panel, %.2f ms each", draws,
                      draws > 0 ? drawUs / 1000.0 / draws : 0.0);
    }

    if (gpuFrames > 0)
    {
        uint64_t gpuUs = 0;
        for (const Profiler::GpuEntry& g : gpu)
        {
            gpuUs += g.us;
        }
        DEKI_LOG_INFO("Profile: the GPU, %.2f ms a frame (%u frames)", gpuUs / 1000.0 / gpuFrames,
                      static_cast<unsigned>(gpuFrames));
        for (const Profiler::GpuEntry& g : gpu)
        {
            DEKI_LOG_INFO("Profile:   GPU %-18s %.2f ms a frame", g.name.c_str(), g.us / 1000.0 / gpuFrames);
        }
    }

    const double perFrame = renderFrames > 0 ? 1.0 / renderFrames : 0.0;
    for (size_t i = 0; i < items.size() && i < kItemsShown; ++i)
    {
        const Profiler::Entry& e = items[i];
        DEKI_LOG_INFO("Profile:   %-22s %.2f ms a frame (content %.2f, blit %.2f), %.1f draws, %.0f pixels",
                      ItemName(e), (e.contentUs + e.blitUs) * perFrame / 1000.0, e.contentUs * perFrame / 1000.0,
                      e.blitUs * perFrame / 1000.0, e.draws * perFrame, e.pixels * perFrame);
    }
    for (size_t i = 0; i < paths.size() && i < kPathsShown; ++i)
    {
        const Profiler::PathEntry& p = paths[i];
        DEKI_LOG_INFO("Profile:   path %-17s %.2f ms a frame, %.1f blits, %.0f pixels, %.1f ns a pixel",
                      p.name ? p.name : "?", p.us * perFrame / 1000.0, p.blits * perFrame, p.pixels * perFrame,
                      p.pixels ? 1000.0 * static_cast<double>(p.us) / static_cast<double>(p.pixels) : 0.0);
    }
    for (size_t i = 0; i < objects.size() && i < kObjectsShown; ++i)
    {
        const Profiler::ObjectEntry& o = objects[i];
        DEKI_LOG_INFO("Profile:   object %s (%s): %.2f ms a frame (changes %.2f, content %.2f, blit %.2f), "
                      "%.0f pixels",
                      o.path.c_str(), o.type ? o.type : "?", (o.measureUs + o.contentUs + o.blitUs) * perFrame / 1000.0,
                      o.measureUs * perFrame / 1000.0, o.contentUs * perFrame / 1000.0, o.blitUs * perFrame / 1000.0,
                      o.pixels * perFrame);
    }
}
}  // namespace

uint64_t ProfileNowUs()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000u + static_cast<uint64_t>(t.tv_nsec) / 1000u;
}

bool ProfileRequested()
{
    return access("profile", F_OK) == 0;
}

void StartProfile(Deki::IDisplay* display, AnbernicDisplay* copier)
{
    s_Copier = copier;
    s_On = true;
    char words[64] = {};
    if (std::FILE* f = std::fopen("profile", "rb"))
    {
        const size_t n = std::fread(words, 1, sizeof(words) - 1, f);
        words[n] = '\0';
        std::fclose(f);
    }
    if (std::strstr(words, "trace") && display)
    {
        display->GetDisplaySize(&s_ScreenW, &s_ScreenH);
        s_Trace = std::fopen("trace.txt", "wb");
        if (s_Trace)
        {
            std::fputs("# P id us stepMs camX camY: handed over; S id us: up on the panel\n", s_Trace);
            DEKI_LOG_INFO("Profile: every frame traced to trace.txt");
        }
    }
    DekiRendering::RenderProfiler::Enable(&ProfileNowUs);
    DEKI_LOG_INFO("Profile: on, as the file \"profile\" is beside the game; a report every 2 s");
}

bool Profiling()
{
    return s_On;
}

void ProfileShown(uint64_t id, uint64_t us)
{
    if (!s_Trace)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(s_TraceMutex);
    std::fprintf(s_Trace, "S %llu %llu\n", static_cast<unsigned long long>(id), static_cast<unsigned long long>(us));
}

#ifdef DEKI_DEVELOPMENT
namespace
{

// "overrides": its lines (DevTweaks), read once, and which are applied.
std::vector<std::string> s_Overrides;
std::vector<bool> s_OverrideDone;
bool s_OverridesRead = false;
int s_OverrideFrames = 0;

void ReadOverrides()
{
    s_OverridesRead = true;
    std::FILE* f = std::fopen("overrides", "rb");
    if (!f)
    {
        return;
    }
    char line[512];
    while (std::fgets(line, sizeof(line), f))
    {
        std::string text = line;
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        {
            text.pop_back();
        }
        if (!text.empty() && text[0] != '#')
        {
            s_Overrides.push_back(text);
        }
    }
    std::fclose(f);
    s_OverrideDone.assign(s_Overrides.size(), false);
    DEKI_LOG_INFO("Overrides: %d from the file \"overrides\"", static_cast<int>(s_Overrides.size()));
}

}  // namespace

void ApplyOverrides()
{
    if (!s_OverridesRead)
    {
        ReadOverrides();
    }
    // A few seconds' frames to find what they name, as the scene loads.
    if (s_Overrides.empty() || s_OverrideFrames > 600)
    {
        return;
    }
    ++s_OverrideFrames;
    for (size_t i = 0; i < s_Overrides.size(); ++i)
    {
        if (s_OverrideDone[i])
        {
            continue;
        }
        std::string said;
        const DekiRendering::DevTweaks::Result result = DekiRendering::DevTweaks::Apply(s_Overrides[i], said);
        if (result == DekiRendering::DevTweaks::Result::NotYet && s_OverrideFrames < 600)
        {
            continue;
        }
        s_OverrideDone[i] = true;
        if (result == DekiRendering::DevTweaks::Result::Done)
        {
            DEKI_LOG_INFO("Overrides: %s", said.c_str());
        }
        else
        {
            DEKI_LOG_WARNING("Overrides: %s", said.c_str());
        }
    }
}
#else
void ApplyOverrides()
{
}
#endif

void ProfileFrame(uint64_t id)
{
    ApplyOverrides();
    if (!s_On)
    {
        return;
    }
    const uint64_t now = ProfileNowUs();
    if (s_Trace)
    {
        // The camera this frame was drawn through, in screen pixels.
        double camX = 0.0;
        double camY = 0.0;
        if (const DekiRendering::CameraComponent* camera = FindCamera())
        {
            const DekiRendering::FrameCamera fc = camera->CaptureFrameCamera(s_ScreenW, s_ScreenH);
            camX = static_cast<double>(fc.camX) * fc.ppm;
            camY = static_cast<double>(fc.camY) * fc.ppm;
        }
        std::lock_guard<std::mutex> lock(s_TraceMutex);
        std::fprintf(s_Trace, "P %llu %llu %.3f %.2f %.2f\n", static_cast<unsigned long long>(id),
                     static_cast<unsigned long long>(now), Deki::Time::GetDeltaTimeF(), camX, camY);
    }
    if (s_LastFrameUs != 0)
    {
        const uint64_t gap = now - s_LastFrameUs;
        const Deki::Engine::FrameTimings t = Deki::Engine::GetInstance().GetLastFrameTimings();
        ++s_Frames;
        s_FrameUs += gap;
        s_LongestUs = std::max(s_LongestUs, gap);
        s_UpdateMs += t.update;
        s_RenderMs += t.render;
        s_PresentMs += t.present;
    }
    else
    {
        s_WindowStartUs = now;
    }
    s_LastFrameUs = now;
    if (now - s_WindowStartUs >= kWindowUs)
    {
        Report(now - s_WindowStartUs);
        if (s_Trace)
        {
            std::lock_guard<std::mutex> lock(s_TraceMutex);
            std::fflush(s_Trace);
        }
        s_Frames = 0;
        s_FrameUs = 0;
        s_LongestUs = 0;
        s_UpdateMs = 0;
        s_RenderMs = 0;
        s_PresentMs = 0;
        s_WindowStartUs = now;
    }
}

}  // namespace DekiAnbernic

#else  // not on the device

namespace DekiAnbernic
{

bool ProfileRequested()
{
    return false;
}
void StartProfile(Deki::IDisplay*, AnbernicDisplay*)
{
}
bool Profiling()
{
    return false;
}
void ApplyOverrides()
{
}
void ProfileFrame(uint64_t)
{
}
void ProfileShown(uint64_t, uint64_t)
{
}
uint64_t ProfileNowUs()
{
    return 0;
}

}  // namespace DekiAnbernic

#endif
