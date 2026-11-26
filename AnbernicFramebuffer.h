#pragma once

#include <cstdint>

namespace DekiAnbernic
{

/// The framebuffer's mode while a game shows on it: the panel's size,
/// ARGB8888, two pages to flip between. The firmware's own mode is put back
/// when the game quits: its menu draws in a mode of its own (16 bits a pixel,
/// one page, on the stock firmware). Both displays set it: the CPU one writes
/// the pages itself, and the GPU's driver offers window surfaces only while
/// the framebuffer is at 32 bits a pixel.
class FramebufferMode
{
public:
    /// Saves the mode `fd` (/dev/fb0) has, then sets width x height at 32 bits
    /// a pixel with two pages, or one when the driver has no memory for two.
    /// False, with the reason logged under `who`, when it does not end up at
    /// 32 bits a pixel.
    bool Set(int fd, int32_t width, int32_t height, const char* who);

    /// Puts back the mode Set saved, if it saved one.
    void Restore(int fd);

private:
    // A struct fb_var_screeninfo (160 bytes).
    alignas(8) unsigned char m_Saved[160] = {};
    bool m_HasSaved = false;
};

/// Blanks every page of the framebuffer behind `fd` and shows the first, so
/// the firmware gets a black screen back rather than the game's last frame.
void ClearFramebuffer(int fd);

}  // namespace DekiAnbernic
