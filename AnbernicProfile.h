#pragma once

#include <cstdint>

namespace DekiAnbernic
{

class AnbernicDisplay;
}

namespace Deki
{
class IDisplay;
}

namespace DekiAnbernic
{

/// Whether this run measures where its frames' time goes: when a file named
/// "profile" is in the game's folder on the card, beside DekiGame. When that
/// file says "trace", every frame is also written to trace.txt beside it:
/// when the game handed it over, its time step, where the camera was in
/// screen pixels, and when it went up on the panel.
bool ProfileRequested();

/// Writes to the log, every 2 seconds, how long frames took and where the
/// time went: the engine's update, render and present, what each kind of
/// component and each blit path cost to draw (deki-rendering's
/// RenderProfiler), the objects that cost most, and, for the CPU display
/// (`copier`, null on the GPU), how long its own thread took to copy a frame
/// to the panel. Timing every draw costs a little, so it runs only when
/// ProfileRequested.
void StartProfile(Deki::IDisplay* display, AnbernicDisplay* copier);

/// Whether StartProfile turned the report on.
bool Profiling();

/// Once a frame, from the display's Present on the game's thread: counts the
/// frame (`id`, counted by the display) and writes the report when 2 seconds
/// have passed.
void ProfileFrame(uint64_t id);

/// In a development build (DEKI_DEVELOPMENT), once a frame from the
/// display's Present: applies a file named "overrides" beside DekiGame, if
/// there is one, as soon as the scene has the objects it names, so a scene
/// can be measured with parts of it changed without building it again. One
/// change a line ('#' starts a comment):
///
///   hide <path>                              the object is made inactive
///   set <path> <Component> <field> <number>  a number, bool (0 or 1) or
///                                            enum (its value) field
///
/// A path is the object's name and its parents', from the scene's top, with
/// '/' between ("Root/Ground/Objects"); a component is its full class name
/// ("Deki3D::Mesh3DSettings"). The lines are DekiRendering::DevTweaks' (fps too);
/// what applies and what does not is logged.
void ApplyOverrides();

/// From the display's own thread: frame `id` went up on the panel at `us`.
void ProfileShown(uint64_t id, uint64_t us);

/// Microseconds, monotonic.
uint64_t ProfileNowUs();

}  // namespace DekiAnbernic
