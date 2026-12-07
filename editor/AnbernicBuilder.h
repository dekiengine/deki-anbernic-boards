#pragma once

// Builds a Deki game for an Anbernic handheld with its stock firmware, and
// installs it on the handheld's SD card.
//
// In this package's editor/ folder, so it is compiled into the package's
// editor-side DLL and registered when a project has the package installed,
// and never into a game, which leaves editor/ out. It claims the framework id
// "anbernic"; platforms/anbernic_rg40xx_h/anbernic_rg40xx_h.json names it.
//
// The game is the desktop build's kind of build (one executable, from
// CMakeGen::GenerateExecutableCMakeLists) cross-compiled for 64-bit ARM Linux:
//   - the toolchain file comes from the platform's frameworkOptions
//     (toolchainPrefix, cpuFlags, static) and names the Arm GNU Toolchain the
//     editor installs (AnbernicToolchain.h)
//   - only the packages active for the platform are compiled, so nothing
//     written for SDL3, ESP-IDF or Bluetooth reaches the ARM compiler
//   - the platform's cxxFlags are the optimisation, for the engine and the game
//   - without "static", the C library stays shared, so the game can load the
//     GPU's driver: the toolchain's C library ships beside it in runtime/,
//     and a static starter (resources/launcher) runs it through that
//     library's loader, whatever C library the firmware has
// then packed as a stock firmware app (StockApp.h) in <build>/APPS/.
//
// Deploy ("Install") copies it to Roms/APPS/ on an Anbernic SD card in a
// removable drive: the card in a reader.

#include <deki-editor/IconsTabler.h>
#include <deki-editor/Localization.h>
#include <deki-editor/build/FirmwareBuilderBase.h>

#include "AnbernicToolchain.h"
#include "SshInstall.h"

#include <filesystem>
#include <string>
#include <vector>

namespace DekiEditor
{

class AnbernicBuilder : public FirmwareBuilderBase
{
public:
    AnbernicBuilder();
    ~AnbernicBuilder() override;

    // Core operations
    void Build(const std::string& projectPath, BuildOutputCallback outputCallback = nullptr,
               BuildProgressCallback progressCallback = nullptr) override;
    void Clean(const std::string& projectPath, BuildOutputCallback outputCallback = nullptr,
               BuildProgressCallback progressCallback = nullptr) override;

    // Deploy: install the app on an Anbernic SD card
    bool SupportsDeploy() const override { return true; }
    const char* GetDeployLabel() const override { return "Install"; }
    std::vector<DeployTarget> EnumerateDeployTargets() const override;
    void Deploy(const std::string& projectPath, const std::string& deployTargetId,
                BuildOutputCallback outputCallback = nullptr,
                BuildProgressCallback progressCallback = nullptr) override;

    // Toolchain: the Arm GNU Toolchain (installable) and the host tools (found)
    bool IsToolchainInstalled() const override;
    std::string GetToolchainStatus() const override;
    std::vector<ToolchainComponent> GetToolchainComponents() const override;
    void CheckForToolchainUpdates(std::function<void()> onComplete = nullptr) override;

    // Build file generation
    bool GenerateBuildFiles(const std::string& projectPath, const PlatformConfig& config,
                            const std::vector<std::string>& packageDefines) override;

    // Identity
    const char* GetName() const override { return "Anbernic"; }
    const char* GetIcon() const override { return ICON_TI_DEVICE_GAMEPAD; }
    const char* GetDescription() const override
    {
        return TrMark("Build a game for an Anbernic handheld with its stock firmware, and install it on its SD card");
    }
    std::string GetFrameworkId() const override { return "anbernic"; }
    std::vector<std::pair<std::string, std::string>> DescribePlatform(const PlatformConfig& config) const override;
    std::vector<std::string> ValidatePlatform(const PlatformConfig& config) const override;
    // The screen size and Install over Wi-Fi (frameworkOptions sshHost,
    // sshUser, sshCard), in the platform editor.
    std::unique_ptr<IPlatformEditorUI> CreateEditorUI(const PlatformConfig& config) const override;

    /// The handheld's address for Install over Wi-Fi, from the platform
    /// (frameworkOptions sshHost and sshUser); false when it has none.
    static bool SshTargetOf(const PlatformConfig& config, SshTarget& target);
    /// The folder the handheld's card is at (frameworkOptions sshCard).
    static std::string SshCardOf(const PlatformConfig& config);

    std::string GetBuildDirectory(const std::string& projectPath) const override;
    // The boot payload, which the app takes as its flash/ (F:/ on the device).
    std::string GetBootPayloadDirectory(const std::string& projectPath) const override
    {
        return GetBuildDirectory(projectPath) + "/flash";
    }

    // ---- the parts a test reaches -------------------------------------------

    /// The CMake toolchain file for `config`, with the cross compiler at
    /// `compilerBin` (its bin/ folder).
    static std::string ToolchainFileText(const PlatformConfig& config, const std::string& compilerBin);

    /// The CMake configure line run in the build directory.
    std::string ConfigureCommand(const std::string& buildDir) const;

    /// The build directory of platform `platformId`: generated/build/<id>.
    static std::filesystem::path BuildDirectoryFor(const std::string& projectPath, const std::string& platformId);

    /// The project's name, from deki.json; its folder's name when it has none.
    static std::string ProjectName(const std::string& projectPath);

    /// Where the installed cross compiler's bin/ folder is.
    static std::string CompilerBinDir();

    /// What a device must have for the packages a build for `config`
    /// compiles, into `needs`, sorted, each once: the store offers the app
    /// only to devices that have them. False, with `error` set, for a need
    /// that is not a store need name.
    static bool DeviceNeeds(const std::string& projectPath, const PlatformConfig& config,
                            const std::vector<std::string>& packageDefines, std::vector<std::string>& needs,
                            std::string& error);

    /// The files of the toolchain's C library that a game linked to it ships
    /// in runtime/, the loader first.
    static const std::vector<std::string>& RuntimeLibraryNames();

    /// Where the C library file `name` is in the toolchain whose bin/ folder
    /// is `compilerBin` and whose tools start with `prefix`; empty when it is
    /// not there.
    static std::filesystem::path FindRuntimeLibrary(const std::string& compilerBin, const std::string& prefix,
                                                    const std::string& name);

private:
    AnbernicHostTools m_HostTools;

    void DoBuild(const std::string& projectPath, BuildOutputCallback out, BuildProgressCallback progress);
    void DoClean(const std::string& projectPath, BuildOutputCallback out, BuildProgressCallback progress);
    void DoDeploy(const std::string& projectPath, const std::string& cardId, BuildOutputCallback out,
                  BuildProgressCallback progress);
    void DoDeployOverSsh(const std::string& projectPath, const SshTarget& target, BuildOutputCallback out,
                         BuildProgressCallback progress);

    bool CompilerInstalled() const;
    // For a game linked to the shared C library: <buildDir>/runtime/ with the
    // toolchain's C library, stripped, and <buildDir>/launcher/DekiGame, the
    // static starter built from the package's resources/launcher. False, with
    // `error` set, when a file is missing or a tool fails.
    bool PackRuntime(const std::string& buildDir, const std::string& packageDir, const BuildOutputCallback& out,
                     std::string& error);
    // Runs `command` in `workDir`, its output to `out`. The exit code.
    int Run(const std::string& command, const std::string& workDir, const BuildOutputCallback& out);
    void Fail(const std::string& error, const BuildOutputCallback& out, const BuildProgressCallback& progress);
    void Report(BuildState state, const std::string& text, float value, const BuildProgressCallback& progress);
};

}  // namespace DekiEditor
