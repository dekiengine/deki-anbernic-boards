#include "AnbernicInput.h"
#include "AnbernicVolume.h"
#include "Keys.h"  // from deki-input

#include <deki/Time.h>

#if defined(__linux__) && !defined(DEKI_EDITOR)
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <csignal>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <deki/LogSystem.h>
#endif

namespace DekiAnbernic
{

namespace
{
// The buttons of Anbernic's H700 handhelds, as the stock firmware's kernel
// reports them (linux/input-event-codes.h names them after other buttons).
enum AnbernicCode : uint16_t
{
    kCodeUp = 103,
    kCodeLeft = 105,
    kCodeRight = 106,
    kCodeDown = 108,
    kCodeA = 304,       // BTN_SOUTH
    kCodeB = 305,       // BTN_EAST
    kCodeY = 306,       // BTN_C
    kCodeX = 307,       // BTN_NORTH
    kCodeL1 = 308,      // BTN_WEST
    kCodeR1 = 309,      // BTN_Z
    kCodeSelect = 310,  // BTN_TL
    kCodeStart = 311,   // BTN_TR
    kCodeMenu = 312,    // BTN_TL2; a short press also sends 354 (KEY_GOTO), left alone
    kCodeL2 = 314,      // BTN_SELECT
    kCodeR2 = 315,      // BTN_START
};

// Their axes: the d-pad is a hat, the left stick two axes.
enum AnbernicAxis : uint16_t
{
    kAxisX = 0,       // ABS_X, the left stick where a firmware reports it so
    kAxisY = 1,       // ABS_Y
    kAxisStickX = 2,  // ABS_Z, the left stick on the stock firmware
    kAxisStickY = 3,  // ABS_RX
    kAxisHatX = 16,   // ABS_HAT0X, the d-pad
    kAxisHatY = 17,   // ABS_HAT0Y
};
}  // namespace

uint32_t AnbernicInput::KeyForCode(uint16_t code)
{
    namespace Keys = DekiInput::Keys;
    switch (code)
    {
        case kCodeUp: return Keys::Up;
        case kCodeDown: return Keys::Down;
        case kCodeLeft: return Keys::Left;
        case kCodeRight: return Keys::Right;
        case kCodeA:
        case kCodeStart: return Keys::Enter;
        case kCodeB: return Keys::Esc;
        case kCodeX: return Keys::Space;
        case kCodeY: return Keys::Tab;
        case kCodeSelect: return Keys::Backspace;
        case kCodeL1: return Keys::Q;
        case kCodeR1: return Keys::E;
        case kCodeL2: return Keys::Z;
        case kCodeR2: return Keys::C;
        default: return 0;
    }
}

bool AnbernicInput::IsQuitCode(uint16_t code)
{
    return code == kCodeMenu;
}

bool AnbernicInput::KeysForAxis(uint16_t code, uint32_t* low, uint32_t* high)
{
    namespace Keys = DekiInput::Keys;
    switch (code)
    {
        case kAxisX:
        case kAxisStickX:
        case kAxisHatX:
            *low = Keys::Left;
            *high = Keys::Right;
            return true;
        case kAxisY:
        case kAxisStickY:
        case kAxisHatY:
            *low = Keys::Up;
            *high = Keys::Down;
            return true;
        default: return false;
    }
}

int8_t AnbernicInput::DirectionOf(int32_t value, int32_t low, int32_t high)
{
    if (high <= low)
    {
        return 0;
    }
    // Twice the distance from the centre, against the range: past half of
    // either half, the axis points that way.
    const int64_t offset = 2 * static_cast<int64_t>(value) - low - high;
    const int64_t range = static_cast<int64_t>(high) - low;
    if (2 * offset > range)
    {
        return 1;
    }
    if (2 * offset < -range)
    {
        return -1;
    }
    return 0;
}

AnbernicInput::~AnbernicInput()
{
    Shutdown();
}

void AnbernicInput::RegisterEventCallback(const DekiInput::InputEventCallback& callback)
{
    m_EventCallbacks.push_back(callback);
}

void AnbernicInput::Notify(const DekiInput::InputEvent& event)
{
    for (const auto& callback : m_EventCallbacks)
    {
        callback(event);
    }
}

bool AnbernicInput::GetPointerPosition([[maybe_unused]] int32_t* x, [[maybe_unused]] int32_t* y) const
{
    return false;  // no touch screen, no mouse
}

bool AnbernicInput::IsKeyPressed(uint32_t key) const
{
    auto it = m_KeyDownCount.find(key);
    return it != m_KeyDownCount.end() && it->second > 0;
}

void AnbernicInput::Press(uint32_t key, bool down)
{
    int& count = m_KeyDownCount[key];
    const bool wasDown = count > 0;
    count = down ? count + 1 : (count > 0 ? count - 1 : 0);
    const bool isDown = count > 0;
    if (wasDown == isDown)
    {
        return;  // another button already holds this key
    }
    DekiInput::InputEvent event{};
    event.timestamp = Deki::Time::GetTime();
    event.type = isDown ? DekiInput::InputEventType::KeyDown : DekiInput::InputEventType::KeyUp;
    event.key = key;
    event.pressed = isDown;
    Notify(event);
}

float AnbernicInput::AxisPosition(int32_t value, int32_t low, int32_t high)
{
    if (high <= low)
    {
        return 0.0f;
    }
    const float position = (2.0f * static_cast<float>(value) - static_cast<float>(low) - static_cast<float>(high)) /
                           static_cast<float>(high - low);
    return position < -1.0f ? -1.0f : (position > 1.0f ? 1.0f : position);
}

bool AnbernicInput::GetStick(int stick, float* x, float* y) const
{
    // The stock firmware reports the left stick as ABS_Z and ABS_RX and the
    // right as ABS_RY and ABS_RZ; another may use ABS_X and ABS_Y for the left.
    if (stick != 0 && stick != 1)
    {
        return false;
    }
    for (const Device& device : m_Devices)
    {
        uint16_t codeX = stick == 0 ? 2 : 4;
        uint16_t codeY = stick == 0 ? 3 : 5;
        if (stick == 0 && device.axes[codeX].high <= device.axes[codeX].low)
        {
            codeX = 0;
            codeY = 1;
        }
        const Axis& ax = device.axes[codeX];
        const Axis& ay = device.axes[codeY];
        if (ax.high > ax.low && ay.high > ay.low)
        {
            *x = AxisPosition(ax.value, ax.low, ax.high);
            *y = -AxisPosition(ay.value, ay.low, ay.high);  // the device's down is positive
            return true;
        }
    }
    return false;
}

void AnbernicInput::MoveAxis(Axis& axis, uint16_t code, int32_t value)
{
    axis.value = value;
    uint32_t low = 0;
    uint32_t high = 0;
    if (!KeysForAxis(code, &low, &high))
    {
        return;
    }
    const int8_t direction = DirectionOf(value, axis.low, axis.high);
    if (direction == axis.direction)
    {
        return;
    }
    if (axis.direction != 0)
    {
        Press(axis.direction < 0 ? low : high, false);
    }
    if (direction != 0)
    {
        Press(direction < 0 ? low : high, true);
    }
    axis.direction = direction;
}

#if defined(__linux__) && !defined(DEKI_EDITOR)

namespace
{
constexpr int kMaxEventDevices = 16;

// Set when the system asks the game to stop (SIGTERM, SIGINT, SIGHUP), read
// at the next Update: the game then quits as it does on Menu, so the screen
// is put back as the firmware left it. A second signal stops it at once.
volatile std::sig_atomic_t s_StopAsked = 0;

void OnStopSignal(int)
{
    s_StopAsked = 1;
}

void CatchStopSignals()
{
    struct sigaction action{};
    action.sa_handler = OnStopSignal;
    action.sa_flags = SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGHUP, &action, nullptr);
}
}  // namespace

bool AnbernicInput::Initialize()
{
    if (m_Initialized)
    {
        return true;
    }

    // Every input device, by name. The buttons are the one the firmware
    // names ANBERNIC-keys; the others (the power key, headphones) are the
    // firmware's.
    std::vector<Device> found;
    for (int i = 0; i < kMaxEventDevices; ++i)
    {
        char path[32];
        std::snprintf(path, sizeof(path), "/dev/input/event%d", i);
        const int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
        {
            continue;
        }
        char name[128] = {};
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        DEKI_LOG_INFO("AnbernicInput: %s is \"%s\"", path, name);
        Device device;
        device.fd = fd;
        device.name = name;
        found.push_back(std::move(device));
    }

    for (Device& device : found)
    {
        if (device.name == kDeviceName)
        {
            m_Devices.push_back(std::move(device));
            device.fd = -1;
        }
    }
    if (m_Devices.empty())
    {
        // Another firmware may name it otherwise: every device with a gamepad
        // button, so the game still has its buttons.
        DEKI_LOG_WARNING("AnbernicInput: no device is named %s; reading every device with gamepad buttons",
                         kDeviceName);
        for (Device& device : found)
        {
            unsigned long keys[(KEY_MAX + 1) / (8 * sizeof(unsigned long)) + 1] = {};
            ioctl(device.fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
            const unsigned long bits = 8 * sizeof(unsigned long);
            if ((keys[kCodeA / bits] >> (kCodeA % bits)) & 1ul)
            {
                m_Devices.push_back(std::move(device));
                device.fd = -1;
            }
        }
    }
    for (Device& device : found)
    {
        if (device.fd >= 0)
        {
            close(device.fd);
        }
    }
    if (m_Devices.empty())
    {
        DEKI_LOG_ERROR("AnbernicInput: no input device has the handheld's buttons");
        return false;
    }

    // The range of each axis, so a stick counts as pushed half way out
    // whatever numbers its device uses.
    for (Device& device : m_Devices)
    {
        for (uint16_t code = 0; code < 64; ++code)
        {
            input_absinfo info{};
            if (ioctl(device.fd, EVIOCGABS(code), &info) == 0)
            {
                device.axes[code].low = info.minimum;
                device.axes[code].high = info.maximum;
                device.axes[code].value = info.value;
            }
        }
        DEKI_LOG_INFO("AnbernicInput: reading the buttons from \"%s\"", device.name.c_str());
    }
    CatchStopSignals();
    m_Initialized = true;
    return true;
}

void AnbernicInput::Shutdown()
{
    for (Device& device : m_Devices)
    {
        if (device.fd >= 0)
        {
            close(device.fd);
        }
    }
    m_Devices.clear();
    m_KeyDownCount.clear();
    m_Initialized = false;
    // The system's level, as the game found it.
    AnbernicVolume::Restore();
}

void AnbernicInput::Update()
{
    if (!m_Initialized)
    {
        return;
    }
    if (s_StopAsked != 0)
    {
        s_StopAsked = 0;
        DEKI_LOG_INFO("AnbernicInput: asked to stop; quitting as on Menu");
        DekiInput::InputEvent event{};
        event.timestamp = Deki::Time::GetTime();
        event.type = DekiInput::InputEventType::AppQuit;
        Notify(event);
    }
    for (Device& device : m_Devices)
    {
        input_event ev{};
        while (read(device.fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev)))
        {
            if (ev.type == EV_ABS && ev.code < 64)
            {
                MoveAxis(device.axes[ev.code], ev.code, ev.value);
                continue;
            }
            // The volume buttons turn the handheld's own volume, repeating
            // while held; the game sees no key for them.
            if (ev.type == EV_KEY && (ev.code == KEY_VOLUMEUP || ev.code == KEY_VOLUMEDOWN))
            {
                if (ev.value != 0)
                {
                    AnbernicVolume::Step(ev.code == KEY_VOLUMEUP ? 1 : -1);
                }
                continue;
            }
            // value 2 is the kernel's auto-repeat; the engine repeats on its own.
            if (ev.type != EV_KEY || ev.value == 2)
            {
                continue;
            }
            const bool down = ev.value != 0;
            if (IsQuitCode(ev.code))
            {
                if (down)
                {
                    DekiInput::InputEvent event{};
                    event.timestamp = Deki::Time::GetTime();
                    event.type = DekiInput::InputEventType::AppQuit;
                    Notify(event);
                }
                continue;
            }
            const uint32_t key = KeyForCode(ev.code);
            if (key == 0)
            {
                DEKI_LOG_INTERNAL("AnbernicInput: button %u %s, which presses no key", static_cast<unsigned>(ev.code),
                                  down ? "down" : "up");
                continue;
            }
            Press(key, down);
        }
    }
}

#else  // not on the device

bool AnbernicInput::Initialize()
{
    return false;
}
void AnbernicInput::Shutdown()
{
}
void AnbernicInput::Update()
{
}

#endif

}  // namespace DekiAnbernic
