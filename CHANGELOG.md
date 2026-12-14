# Changelog

Notable changes to `deki-anbernic-boards`. Engine and editor changes are in the
[engine changelog](https://github.com/dekiengine/deki-engine/blob/master/CHANGELOG.md).

## Unreleased

### Changed
- Examples and hints show the device at `192.168.1.50`, a typical home
  network address, in place of one from the developer's own network.

## 0.60.0

### Changed
- Code moved off C idioms, with no change in behaviour: `[[maybe_unused]]` in
  place of `(void)x`, `()` in place of `(void)` in parameter lists.

## 0.50.0

### Added
- **The RG40XX H's own settings** (`settings/` in its platform): terrain
  is drawn without its photos' relief there (Terrain's Relief off), which
  the Mali-G31 cannot afford beside grass and shadows at 640 x 480. A
  project changes it in its copy of the platform.
- **The RG40XX H names its GPU** (`gpu`: `Mali-G31` in its platform's
  options), so a shader's Inspector measures it there first.
- **A second context for compiling**: the display gives deki-rendering a
  context sharing its own on another thread, with no surface
  (`EGL_KHR_surfaceless_context`), so deki-3d links programs while the
  game draws.
- Development builds: the Build panel's Development Build reaches the game
  (`DEKI_DEVELOPMENT`), so the editor's Frame Debugger can take its frames.
- **The GPU draws the game.** On the RG40XX H the Mali-G31 builds each frame
  through OpenGL ES 3 with deki-rendering's `GLPresenter`: sprites, text,
  shapes, deki-3d's meshes, the 2D light and screen effects, shown with a swap
  that waits for the panel. The platform provides `opengl`, and
  `AnbernicDisplaySetup` has **Use GPU** and **Draw 2D On GPU** (both on).
  When the GPU does not come up, the CPU draws every frame as before. The
  driver is the stock firmware's `/usr/lib/libmali.so`, opened by its path:
  the `libEGL.so.1` the system finds first is Mesa's, which cannot drive it.
- **The game carries its own C library.** The GPU driver needs a shared C
  library, so the game is no longer static: the toolchain's glibc (2.6 MB,
  stripped) ships in `runtime/` with the game, and `DekiGame` is a small
  static starter (`resources/launcher/DekiLauncher.cc`) that runs it through
  that library's loader. The launch script, the store app and Install over
  Wi-Fi run `DekiGame` as before. The game still does not depend on the
  firmware's C library, whatever its version. A platform with `static` on
  builds as before and must not provide `opengl`; the build refuses both.
- **A zip for the Deki store.** With an app ID in the platform's new Store
  section (and a version and version code), each build also makes
  `store/<App>.zip`: the game, its data, its picture and `deki-app.json`,
  which says what the app is, the model it is for, what a device needs (from
  the packages built) and the screen it is laid out for. No launch script: the
  store app on the handheld writes its own. Files are stored, not
  compressed, so the store app unpacks them by copying.
- **Sound.** `AnbernicAudioSetup`, in the RG40XX H boot scene, plays
  deki-audio's mixer on the handheld's speaker and headphones (ALSA card 0,
  device 0, 48 kHz stereo), through the kernel's sound device: the game needs
  no sound library. Without deki-audio it does nothing.
- **The volume follows the launcher.** A game starts at the stock launcher's
  volume (0 to 10), the volume buttons change it, and the launcher shows the
  game's level after it quits.
- **No pop when a game starts or quits.** The codec is muted while its
  amplifier powers up and down, the sound fades in and out over a tenth of a
  second, and the volume changes only while the sound is silent.

### Fixed
- **A stopped game puts the screen back.** SIGTERM, SIGINT and SIGHUP quit
  the game as Menu does, so a game stopped from outside leaves the menu its
  screen as it was.
- **Install over Wi-Fi no longer hangs.** Each step's connection gives up on a
  handheld that stops answering, and a step that is done ends: Windows' ssh
  waited for the editor's input to close, long after the command.

### Changed
- `minEngine` 0.50.0: uses what is new in engine 0.50.0, so an older editor keeps
  this package's previous version.

## 0.40.0

### The Anbernic RG40XX H as a build target
- `anbernic_rg40xx_h`: 640x480 ARGB8888, cross-compiled with Arm's
  `aarch64-none-linux-gnu` toolchain and linked static.
- Display: sets `/dev/fb0` to the panel's size in ARGB8888 with two pages,
  flips between them on its own thread, and puts the firmware's mode back
  when the game quits.
- Input: the buttons from the `ANBERNIC-keys` device, the d-pad and the left
  stick as keys; Menu quits.
- Install: `<Name>.sh` and `<Name>/` in `Roms/APPS/` on a stock firmware card,
  with `Imgs/<Name>.png` as its picture. The script goes last, so the Apps list
  shows the game only once it is whole.

### Install over Wi-Fi
- With the handheld's address in the platform (**Install over Wi-Fi**:
  `frameworkOptions` `sshHost`, `sshUser`, `sshCard`), Install offers it
  beside the SD cards, as the target `ssh:root@<address>`. It copies with the
  computer's own `ssh` and `scp`, logs in with its key only, and installs as
  onto a card: a hidden folder first, every file checked against the build
  (SHA-256) before it replaces the old app, the script last, an app the editor
  did not install left alone. A refused login says how to add the key; the
  README has the steps, and the stock firmware's `/root` permissions trap.

### Sticks
- Both sticks are read as sticks (`DekiInput::GetStick`), from -1 to 1 over
  each axis' own range; the left one still sends the arrow keys too.

### Measuring
- A file named `profile` beside the game turns on a report in its log every
  2 s: frames and their spacing, the engine's update, render and present,
  each kind of component and blit path, the costliest objects, and the
  display thread's copy; on the GPU, what it spent on each stage of a
  frame. With `trace` in that file, every frame also goes to
  `trace.txt`: when it was handed over, its time step, the camera in screen
  pixels, and when it went up on the panel.
