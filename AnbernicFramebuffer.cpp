#include "AnbernicFramebuffer.h"

// The framebuffer exists only on the device. The editor and other hosts
// compile the package for its components and get nothing here.
#if defined(__linux__) && !defined(DEKI_EDITOR)

#include <cstring>

#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <deki/LogSystem.h>

namespace DekiAnbernic
{

bool FramebufferMode::Set(int fd, int32_t width, int32_t height, [[maybe_unused]] const char* who)
{
    static_assert(sizeof(fb_var_screeninfo) <= sizeof(m_Saved), "m_Saved holds a fb_var_screeninfo");
    fb_var_screeninfo var{};
    fb_fix_screeninfo fix{};
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0)
    {
        DEKI_LOG_ERROR("%s: cannot read the framebuffer's mode", who);
        return false;
    }
    std::memcpy(m_Saved, &var, sizeof(var));
    m_HasSaved = true;
    DEKI_LOG_INFO("%s: %.16s found at %ux%u (virtual %ux%u), %u bits per pixel, %u bytes a row, %u bytes of memory",
                  who, fix.id, var.xres, var.yres, var.xres_virtual, var.yres_virtual, var.bits_per_pixel,
                  fix.line_length, fix.smem_len);

    // The panel's size, ARGB8888, and two pages to flip between.
    fb_var_screeninfo want = var;
    want.xres = static_cast<uint32_t>(width);
    want.yres = static_cast<uint32_t>(height);
    want.xres_virtual = want.xres;
    want.yres_virtual = want.yres * 2;
    want.xoffset = 0;
    want.yoffset = 0;
    want.bits_per_pixel = 32;
    want.transp = { 24, 8, 0 };
    want.red = { 16, 8, 0 };
    want.green = { 8, 8, 0 };
    want.blue = { 0, 8, 0 };
    want.activate = FB_ACTIVATE_NOW;
    if (ioctl(fd, FBIOPUT_VSCREENINFO, &want) != 0)
    {
        // One page, if the driver has no memory for two.
        want.yres_virtual = want.yres;
        ioctl(fd, FBIOPUT_VSCREENINFO, &want);
    }
    ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);

    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) != 0)
    {
        DEKI_LOG_ERROR("%s: cannot read the framebuffer's mode", who);
        return false;
    }
    DEKI_LOG_INFO("%s: set to %ux%u (virtual %ux%u), %u bits per pixel, red at bit %u", who, var.xres, var.yres,
                  var.xres_virtual, var.yres_virtual, var.bits_per_pixel, var.red.offset);
    if (var.bits_per_pixel != 32 || var.xres == 0 || var.yres == 0)
    {
        DEKI_LOG_ERROR("%s: the framebuffer stays at %u bits per pixel; it needs 32", who, var.bits_per_pixel);
        return false;
    }
    return true;
}

void FramebufferMode::Restore(int fd)
{
    if (fd < 0 || !m_HasSaved)
    {
        return;
    }
    // The firmware's own mode, which its menu draws in.
    fb_var_screeninfo saved{};
    std::memcpy(&saved, m_Saved, sizeof(saved));
    saved.activate = FB_ACTIVATE_NOW;
    ioctl(fd, FBIOPUT_VSCREENINFO, &saved);
    m_HasSaved = false;
}

void ClearFramebuffer(int fd)
{
    fb_var_screeninfo var{};
    fb_fix_screeninfo fix{};
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0)
    {
        return;
    }
    void* map = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map != MAP_FAILED)
    {
        const size_t pages = var.yres > 0 ? var.yres_virtual / var.yres : 1;
        const size_t bytes = static_cast<size_t>(fix.line_length) * var.yres * (pages > 0 ? pages : 1);
        std::memset(map, 0, bytes < fix.smem_len ? bytes : fix.smem_len);
        munmap(map, fix.smem_len);
    }
    var.yoffset = 0;
    ioctl(fd, FBIOPAN_DISPLAY, &var);
}

}  // namespace DekiAnbernic

#else  // not on the device

namespace DekiAnbernic
{

bool FramebufferMode::Set(int, int32_t, int32_t, const char*)
{
    return false;
}

void FramebufferMode::Restore(int)
{
}

void ClearFramebuffer(int)
{
}

}  // namespace DekiAnbernic

#endif
