#include "AnbernicBuilder.h"

#include "SshInstall.h"
#include "StockApp.h"

#include <deki-editor/EditorTheme.h>
#include <deki-editor/EditorUI.h>
#include "imgui.h"

#include <deki-editor/EditorPaths.h>
#include <deki-editor/EditorSettings.h>
#include <deki-editor/Paths.h>
#include <deki-editor/ShellCommand.h>
#include <deki-editor/build/BuilderDefinition.h>
#include <deki-editor/build/CMakeGenUtils.h>
#include <deki-editor/build/ExecutableCMakeGen.h>
#include <deki-editor/build/PlatformConfig.h>
#include <deki-editor/build/ProjectPaths.h>
#include <deki/LogSystem.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace DekiEditor
{

namespace
{
// What the Anbernic's toolchain tools are called on this host.
#ifdef _WIN32
constexpr const char* kAnbernicHostExe = ".exe";
#else
constexpr const char* kAnbernicHostExe = "";
#endif

constexpr const char* kAnbernicToolchainFile = "toolchain.cmake";

std::string AnbernicCMakePath(std::string path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

// A frameworkOptions value that is written into the toolchain file: letters,
// digits and the punctuation flags and tool names use, nothing CMake or a
// shell reads as syntax.
bool AnbernicIsPlainToken(const std::string& s)
{
    if (s.empty())
    {
        return false;
    }
    for (char c : s)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                        c == '_' || c == '.' || c == '=' || c == '+' || c == ',';
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

std::vector<std::string> AnbernicSplitFlags(const std::string& flags)
{
    std::vector<std::string> out;
    std::istringstream in(flags);
    std::string flag;
    while (in >> flag)
    {
        out.push_back(flag);
    }
    return out;
}

// True when `path` is a 64-bit little-endian ELF for AArch64 (e_machine 183):
// what the handheld runs. Anything else means the cross compiler was not used.
bool AnbernicIsArm64Elf(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    unsigned char h[20] = {};
    if (!in.read(reinterpret_cast<char*>(h), sizeof(h)))
    {
        return false;
    }
    return h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2 /* 64-bit */ &&
           h[5] == 1 /* little-endian */ && h[18] == 183 && h[19] == 0;
}
// The store's name of the system a platform builds for: its storeTarget
// option, or the name of a model this package ships.
std::string AnbernicStoreTarget(const PlatformConfig& config)
{
    const std::string named = config.Option("storeTarget");
    if (!named.empty())
    {
        return named;
    }
    return config.id == "anbernic_rg40xx_h" ? "anbernic-rg40xxh" : std::string();
}

// The version code as a number, or 0 when it is not 1 to 2,000,000,000.
int AnbernicVersionCode(const std::string& text)
{
    if (text.empty() || text.size() > 10 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
    {
        return 0;
    }
    const long long code = std::stoll(text);
    return code >= 1 && code <= 2000000000 ? static_cast<int>(code) : 0;
}

// What a device must have for the packages a build compiles, into `needs`:
// each package names it in its package.json ("deviceNeeds": ["wifi"]).
// Sorted, each once. False, with `error` set, for a need that is not a name
// the store's device list uses: leaving it out would offer the app to
// devices without it.
bool AnbernicDeviceNeeds(const std::string& projectPath, const PlatformConfig& config,
                         const std::vector<std::string>& packageDefines, std::vector<std::string>& needs,
                         std::string& error)
{
    const auto packages = CMakeGen::ScanPackageManifests(projectPath);
    // The packages the platform always needs, whether or not a scene names
    // one of their components, as the build does.
    std::vector<std::string> defines = packageDefines;
    for (const auto& id : config.requiresPackages)
    {
        for (const auto& pkg : packages)
        {
            if ((pkg.id == id || pkg.dirName == id) && !pkg.buildDefine.empty() &&
                std::find(defines.begin(), defines.end(), pkg.buildDefine) == defines.end())
            {
                defines.push_back(pkg.buildDefine);
            }
        }
    }
    const auto active = CMakeGen::ResolveActivePackages(packages, defines, config.Capabilities());
    std::set<std::string> found;
    for (const auto& pkg : packages)
    {
        if (!active.count(pkg.id) && !active.count(pkg.dirName))
        {
            continue;
        }
        std::ifstream in(fs::path(GetPackagesDirectory(projectPath)) / pkg.dirName / "package.json");
        const nlohmann::json manifest = nlohmann::json::parse(in, nullptr, false);
        if (manifest.is_discarded() || !manifest.contains("deviceNeeds") || !manifest["deviceNeeds"].is_array())
        {
            continue;
        }
        for (const auto& need : manifest["deviceNeeds"])
        {
            if (!need.is_string() || !IsStoreNeedName(need.get<std::string>()))
            {
                error = "package '" + pkg.id +
                        "' names a device need that is not lowercase letters, digits and '-': " + need.dump();
                return false;
            }
            found.insert(need.get<std::string>());
        }
    }
    needs.assign(found.begin(), found.end());
    return true;
}
}  // namespace

AnbernicBuilder::AnbernicBuilder()
{
    BuilderDefinition def;
    std::string error;
    if (ParseBuilderDefinition(AnbernicToolchainDefinitionJson(), def, error))
    {
        m_ToolchainMgr.Initialize(def);
    }
    else
    {
        DEKI_LOG_ERROR("AnbernicBuilder: its toolchain definition does not parse: %s", error.c_str());
    }
}

AnbernicBuilder::~AnbernicBuilder()
{
    Cancel();
    if (m_BuildThread.joinable())
    {
        m_BuildThread.join();
    }
}

// ============================================================================
// Paths
// ============================================================================

fs::path AnbernicBuilder::BuildDirectoryFor(const std::string& projectPath, const std::string& platformId)
{
    // Per platform, as every target's build/<id>: two Anbernic platforms in one
    // project must not share a build tree.
    return ProjectPaths::Build(projectPath) / (platformId.empty() ? std::string("anbernic") : platformId);
}

std::string AnbernicBuilder::GetBuildDirectory(const std::string& projectPath) const
{
    return BuildDirectoryFor(projectPath, m_PlatformConfig.id).string();
}

std::string AnbernicBuilder::CompilerBinDir()
{
    return AnbernicCMakePath(EditorPaths::GetToolchainsDir()) + "/" + kAnbernicCompilerInstallPath + "/bin";
}

const std::vector<std::string>& AnbernicBuilder::RuntimeLibraryNames()
{
    // The loader, the C library, and the parts of it that older programs (the
    // GPU's driver) still link by their own names. All from one glibc: the
    // loader refuses parts of another.
    static const std::vector<std::string> kNames = { "ld-linux-aarch64.so.1", "libc.so.6",       "libm.so.6",
                                                     "libdl.so.2",            "libpthread.so.0", "librt.so.1" };
    return kNames;
}

fs::path AnbernicBuilder::FindRuntimeLibrary(const std::string& compilerBin, const std::string& prefix,
                                             const std::string& name)
{
    // The Arm GNU Toolchain keeps its C library in <triple>/libc: the loader
    // in lib/, the rest in lib64/.
    const std::string triple = !prefix.empty() && prefix.back() == '-' ? prefix.substr(0, prefix.size() - 1) : prefix;
    const fs::path libc = fs::path(compilerBin) / ".." / triple / "libc";
    std::error_code ec;
    for (const char* dir : { "lib64", "lib" })
    {
        const fs::path candidate = (libc / dir / name).lexically_normal();
        if (fs::is_regular_file(candidate, ec))
        {
            return candidate;
        }
    }
    return {};
}

std::string AnbernicBuilder::ProjectName(const std::string& projectPath)
{
    std::ifstream in(fs::path(projectPath) / "deki.json");
    const nlohmann::json project = nlohmann::json::parse(in, nullptr, /*allow_exceptions*/ false);
    if (project.is_object() && project.contains("name") && project["name"].is_string() &&
        !project["name"].get<std::string>().empty())
    {
        return project["name"].get<std::string>();
    }
    return fs::path(projectPath).lexically_normal().filename().string();
}

// ============================================================================
// Toolchain
// ============================================================================

bool AnbernicBuilder::CompilerInstalled() const
{
    for (const auto& c : m_ToolchainMgr.GetComponents())
    {
        if (c.id == kAnbernicCompilerComponent)
        {
            return c.status == ToolchainComponentStatus::Installed ||
                   c.status == ToolchainComponentStatus::UpdateAvailable;
        }
    }
    return false;
}

bool AnbernicBuilder::IsToolchainInstalled() const
{
    if (!CompilerInstalled())
    {
        return false;
    }
    for (const auto& tool : m_HostTools.Get())
    {
        if (!tool.ok)
        {
            return false;
        }
    }
    return true;
}

std::string AnbernicBuilder::GetToolchainStatus() const
{
    std::vector<std::string> problems;
    if (!AnbernicHostHasPinnedCompiler())
    {
        problems.push_back("No Arm GNU Toolchain archive is pinned for this host yet, so the editor cannot "
                           "install one: Anbernic builds need a Windows x86_64 machine for now.");
    }
    else if (!CompilerInstalled())
    {
        problems.push_back("The Arm GNU Toolchain (aarch64-none-linux-gnu, about 340 MB) is not installed: "
                           "install it from the Build panel's toolchain list or with install_toolchain_component.");
    }
    for (const auto& tool : m_HostTools.Get())
    {
        if (!tool.ok)
        {
            problems.push_back(tool.problem);
        }
    }
    if (problems.empty())
    {
        std::string status = std::string("Arm GNU Toolchain ") + kAnbernicCompilerVersion;
        for (const auto& tool : m_HostTools.Get())
        {
            status += ", " + tool.displayName + (tool.version.empty() ? "" : " " + tool.version);
        }
        return status;
    }
    std::string status;
    for (const auto& p : problems)
    {
        status += (status.empty() ? "" : " ") + p;
    }
    return status;
}

std::vector<ToolchainComponent> AnbernicBuilder::GetToolchainComponents() const
{
    std::vector<ToolchainComponent> components = m_ToolchainMgr.GetComponents();
    // The host tools the editor cannot install: shown so a missing one is
    // seen, with what to do as the tooltip.
    for (const auto& tool : m_HostTools.Get())
    {
        ToolchainComponent c;
        c.id = tool.id;
        c.displayName = tool.displayName;
        c.status = tool.ok ? ToolchainComponentStatus::Installed : ToolchainComponentStatus::NotInstalled;
        c.installedVersion = tool.version;
        c.canInstall = false;
        c.tooltip = tool.ok ? tool.path : tool.problem;
        components.push_back(c);
    }
    return components;
}

void AnbernicBuilder::CheckForToolchainUpdates(std::function<void()> onComplete)
{
    // The host tools may have been installed since the editor looked.
    m_HostTools.Rescan();
    FirmwareBuilderBase::CheckForToolchainUpdates(std::move(onComplete));
}

// ============================================================================
// Platform
// ============================================================================

std::vector<std::string> AnbernicBuilder::ValidatePlatform(const PlatformConfig& config) const
{
    std::vector<std::string> problems;

    const std::string prefix = config.Option("toolchainPrefix");
    if (prefix.empty())
    {
        problems.push_back(std::string("frameworkOptions.toolchainPrefix is not set; the toolchain this builder "
                                       "installs is ") +
                           kAnbernicCompilerPrefix);
    }
    else if (prefix != kAnbernicCompilerPrefix)
    {
        problems.push_back("frameworkOptions.toolchainPrefix '" + prefix +
                           "' names a toolchain this builder does not install; the one it installs is " +
                           kAnbernicCompilerPrefix);
    }

    const std::string cpuFlags = config.Option("cpuFlags");
    for (const auto& flag : AnbernicSplitFlags(cpuFlags))
    {
        if (flag[0] != '-' || !AnbernicIsPlainToken(flag))
        {
            problems.push_back("frameworkOptions.cpuFlags has '" + flag +
                               "', which is not a compiler flag (a '-' and letters, digits and = . , + _ -)");
        }
    }

    if (config.screenWidth <= 0 || config.screenHeight <= 0)
    {
        problems.push_back("screenWidth and screenHeight must be set: the game renders at that size");
    }

    // A static game cannot load the GPU's driver: the driver brings the
    // firmware's C library, and two C libraries in one program break.
    if (config.OptionBool("static") && config.Capabilities().count("opengl"))
    {
        problems.push_back("frameworkOptions.static is on and the platform provides \"opengl\": a static game "
                           "cannot load the GPU's driver. Turn static off, or take \"opengl\" out of provides");
    }

    const std::string host = config.Option("sshHost");
    if (!host.empty() && !SshNameIsPlain(host))
    {
        problems.push_back("frameworkOptions.sshHost '" + host + "' is not an address (letters, digits and . - _ :)");
    }
    const std::string user = config.Option("sshUser");
    if (!user.empty() && !SshNameIsPlain(user))
    {
        problems.push_back("frameworkOptions.sshUser '" + user + "' is not a user name");
    }
    const std::string card = config.Option("sshCard");
    if (!card.empty() && !SshPathIsPlain(card))
    {
        problems.push_back("frameworkOptions.sshCard '" + card + "' is not a plain folder such as /mnt/mmc");
    }

    // The store's zip, made once the app has an id.
    const std::string appId = config.Option("appId");
    if (!appId.empty())
    {
        if (!IsStoreAppId(appId))
        {
            problems.push_back("frameworkOptions.appId '" + appId +
                               "' is not an app id: two or more parts joined by dots, each of lowercase letters, "
                               "digits, '-' and '_' (com.example.game)");
        }
        if (!IsStoreAppVersion(config.Option("appVersion", "0.1.0")))
        {
            problems.push_back("frameworkOptions.appVersion '" + config.Option("appVersion") +
                               "' is not a version: a letter or digit, then letters, digits and . + - (1.0.2)");
        }
        if (AnbernicVersionCode(config.Option("appVersionCode", "1")) == 0)
        {
            problems.push_back("frameworkOptions.appVersionCode '" + config.Option("appVersionCode") +
                               "' is not a whole number from 1 to 2000000000");
        }
        if (AnbernicStoreTarget(config).empty())
        {
            problems.push_back("frameworkOptions.storeTarget is not set: the Deki store's name of this model");
        }
    }
    return problems;
}

bool AnbernicBuilder::SshTargetOf(const PlatformConfig& config, SshTarget& target)
{
    SshTarget t;
    t.host = config.Option("sshHost");
    t.user = config.Option("sshUser", "root");
    if (t.host.empty() || !SshNameIsPlain(t.host) || !SshNameIsPlain(t.user))
    {
        return false;
    }
    target = t;
    return true;
}

std::string AnbernicBuilder::SshCardOf(const PlatformConfig& config)
{
    return config.Option("sshCard", "/mnt/mmc");
}

namespace
{
// The screen size, as every platform has, and where Install over Wi-Fi goes.
class AnbernicEditorUI : public IPlatformEditorUI
{
public:
    explicit AnbernicEditorUI(const PlatformConfig& config)
    {
        m_ScreenWidth = config.screenWidth > 0 ? config.screenWidth : 640;
        m_ScreenHeight = config.screenHeight > 0 ? config.screenHeight : 480;
        Copy(m_Host, config.Option("sshHost"));
        Copy(m_User, config.Option("sshUser", "root"));
        Copy(m_Card, config.Option("sshCard", "/mnt/mmc"));
        Copy(m_AppId, config.Option("appId"));
        Copy(m_Version, config.Option("appVersion", "0.1.0"));
        Copy(m_VersionCode, config.Option("appVersionCode", "1"));
    }

    void Draw() override
    {
        if (SchematicSectionBegin("Display"))
        {
            BeginPropertyContext();
            EditorUI::Get().PropertyRow("Resolution");
            const float gap = ImGui::GetStyle().ItemSpacing.x;
            const float fieldW = (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("x").x - gap * 2.0f) * 0.5f;
            ImGui::SetNextItemWidth(fieldW);
            SchematicDragInt("##ScreenWidth", &m_ScreenWidth, 1.0f, 1, 16384);
            ImGui::SameLine(0.0f, gap);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(Palette::Dim, "x");
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(fieldW);
            SchematicDragInt("##ScreenHeight", &m_ScreenHeight, 1.0f, 1, 16384);
            m_ScreenWidth = std::max(m_ScreenWidth, 1);
            m_ScreenHeight = std::max(m_ScreenHeight, 1);
            EndPropertyContext();
            SchematicSectionEnd();
        }
        if (SchematicSectionBegin("Install over Wi-Fi"))
        {
            BeginPropertyContext();
            EditorUI& ui = EditorUI::Get();
            ui.PropertyRow("Address");
            ui.InputTextWithHint("##SshHost", "192.168.0.133", m_Host, sizeof(m_Host));
            ui.PropertyRow("User");
            ui.InputText("##SshUser", m_User, sizeof(m_User));
            ui.PropertyRow("Card Folder");
            ui.InputText("##SshCard", m_Card, sizeof(m_Card));
            EndPropertyContext();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Palette::Dim, "%s",
                               Tr("With an address, Install offers the handheld over Wi-Fi beside its SD card. It "
                                  "logs in with this computer's SSH key; the package README says how to add it."));
            ImGui::PopTextWrapPos();
            SchematicSectionEnd();
        }
        if (SchematicSectionBegin("Store"))
        {
            BeginPropertyContext();
            EditorUI& ui = EditorUI::Get();
            ui.PropertyRow("App ID");
            ui.InputTextWithHint("##AppId", "com.example.game", m_AppId, sizeof(m_AppId));
            ui.PropertyRow("Version");
            ui.InputText("##AppVersion", m_Version, sizeof(m_Version));
            ui.PropertyRow("Version Code");
            ui.InputText("##AppVersionCode", m_VersionCode, sizeof(m_VersionCode));
            EndPropertyContext();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Palette::Dim, "%s",
                               Tr("With an app ID, each build also makes a zip for the Deki store. Raise the version "
                                  "code for every version you send."));
            ImGui::PopTextWrapPos();
            SchematicSectionEnd();
        }
    }

    void ApplyToConfig(PlatformConfig& config) const override
    {
        config.screenWidth = m_ScreenWidth;
        config.screenHeight = m_ScreenHeight;
        config.SetOption("sshHost", Trimmed(m_Host));
        config.SetOption("sshUser", Trimmed(m_User).empty() ? "root" : Trimmed(m_User));
        config.SetOption("sshCard", Trimmed(m_Card).empty() ? "/mnt/mmc" : Trimmed(m_Card));
        config.SetOption("appId", Trimmed(m_AppId));
        config.SetOption("appVersion", Trimmed(m_Version).empty() ? "0.1.0" : Trimmed(m_Version));
        config.SetOption("appVersionCode", Trimmed(m_VersionCode).empty() ? "1" : Trimmed(m_VersionCode));
    }

private:
    static void Copy(char (&to)[128], const std::string& from)
    {
        const size_t n = std::min(from.size(), sizeof(to) - 1);
        std::memcpy(to, from.data(), n);
        to[n] = '\0';
    }
    static std::string Trimmed(const char* text)
    {
        std::string s = text;
        const size_t first = s.find_first_not_of(" \t");
        const size_t last = s.find_last_not_of(" \t");
        return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
    }

    int m_ScreenWidth = 640;
    int m_ScreenHeight = 480;
    char m_Host[128] = "";
    char m_User[128] = "";
    char m_Card[128] = "";
    char m_AppId[128] = "";
    char m_Version[128] = "";
    char m_VersionCode[128] = "";
};
}  // namespace

std::unique_ptr<IPlatformEditorUI> AnbernicBuilder::CreateEditorUI(const PlatformConfig& config) const
{
    return std::make_unique<AnbernicEditorUI>(config);
}

// The texts above, marked so the translation table has them.
[[maybe_unused]] static constexpr const char* kAnbernicEditorTexts[] = {
    TrMark("Install over Wi-Fi"),
    TrMark("Address"),
    TrMark("User"),
    TrMark("Card Folder"),
    TrMark("With an address, Install offers the handheld over Wi-Fi beside its SD card. It logs in with this "
           "computer's SSH key; the package README says how to add it."),
    TrMark("Store"),
    TrMark("App ID"),
    TrMark("Version"),
    TrMark("Version Code"),
    TrMark("With an app ID, each build also makes a zip for the Deki store. Raise the version code for every "
           "version you send."),
};

std::vector<std::pair<std::string, std::string>> AnbernicBuilder::DescribePlatform(const PlatformConfig& config) const
{
    std::vector<std::pair<std::string, std::string>> rows;
    rows.push_back({ "Toolchain", config.Option("toolchainPrefix") + " (Arm GNU " + kAnbernicCompilerVersion + ")" });
    rows.push_back({ "CPU", config.Option("cpuFlags") });
    rows.push_back(
        { "Linking", config.OptionBool("static") ? "static" : "dynamic, with its own C library in runtime/" });
    rows.push_back({ "Output", "App in Roms/APPS (stock firmware)" });
    SshTarget ssh;
    rows.push_back({ "Install over Wi-Fi", SshTargetOf(config, ssh) ? ssh.user + "@" + ssh.host : "off" });
    const std::string appId = config.Option("appId");
    rows.push_back({ "Deki store", appId.empty() ? "off" : appId + " " + config.Option("appVersion", "0.1.0") });
    return rows;
}

// ============================================================================
// Build files
// ============================================================================

std::string AnbernicBuilder::ToolchainFileText(const PlatformConfig& config, const std::string& compilerBin)
{
    const std::string prefix = config.Option("toolchainPrefix");
    // aarch64-none-linux-gnu- runs on "aarch64"; the first part of a GNU triple
    // is the processor.
    const std::string processor = prefix.substr(0, prefix.find('-'));
    const std::string tools = AnbernicCMakePath(compilerBin) + "/" + prefix;
    const std::string cpu = config.Option("cpuFlags");

    std::ostringstream f;
    f << "# Generated by Deki Editor — do not edit\n";
    f << "# Cross-compiles for " << config.displayName << " with the Arm GNU Toolchain " << kAnbernicCompilerVersion
      << ",\n";
    f << "# from the platform's frameworkOptions (toolchainPrefix, cpuFlags, static).\n";
    f << "set(CMAKE_SYSTEM_NAME Linux)\n";
    f << "set(CMAKE_SYSTEM_PROCESSOR " << processor << ")\n";
    f << "set(_DEKI_TOOLS \"" << tools << "\")\n";
    f << "set(CMAKE_C_COMPILER \"${_DEKI_TOOLS}gcc" << kAnbernicHostExe << "\")\n";
    f << "set(CMAKE_CXX_COMPILER \"${_DEKI_TOOLS}g++" << kAnbernicHostExe << "\")\n";
    f << "set(CMAKE_AR \"${_DEKI_TOOLS}ar" << kAnbernicHostExe << "\" CACHE FILEPATH \"\")\n";
    f << "set(CMAKE_RANLIB \"${_DEKI_TOOLS}ranlib" << kAnbernicHostExe << "\" CACHE FILEPATH \"\")\n";
    f << "set(CMAKE_STRIP \"${_DEKI_TOOLS}strip" << kAnbernicHostExe << "\" CACHE FILEPATH \"\")\n";
    f << "set(CMAKE_C_FLAGS_INIT \"" << cpu << "\")\n";
    f << "set(CMAKE_CXX_FLAGS_INIT \"" << cpu << "\")\n";
    if (config.OptionBool("static"))
    {
        // The game carries its own C and C++ libraries, so it does not depend
        // on the ones the handheld's firmware has.
        f << "set(CMAKE_EXE_LINKER_FLAGS_INIT \"-static\")\n";
    }
    else
    {
        // The C library shared, so the game can load the GPU's driver; it
        // ships beside the game (runtime/), as does a static starter that
        // runs it through that library's loader. The C++ library stays in
        // the game.
        f << "set(CMAKE_EXE_LINKER_FLAGS_INIT \"-static-libstdc++ -static-libgcc\")\n";
    }
    // Programs (the reflection codegen's compiler) come from this machine;
    // libraries and headers only from the cross toolchain.
    f << "set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)\n";
    f << "set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)\n";
    f << "set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)\n";
    return f.str();
}

std::string AnbernicBuilder::ConfigureCommand(const std::string& buildDir) const
{
    const AnbernicHostTool cmake = m_HostTools.Find("cmake");
    const AnbernicHostTool ninja = m_HostTools.Find("ninja");
    const AnbernicHostTool gcc = m_HostTools.Find("host-gcc");
    // Release, with the platform's cxxFlags as the optimisation (the generated
    // CMakeLists says so). The reflection codegen's compiler is named rather
    // than searched for, so it is the one the toolchain status checked.
    return "\"" + cmake.path + "\" -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release" +
           " \"-DCMAKE_TOOLCHAIN_FILE=" + AnbernicCMakePath(buildDir) + "/" + kAnbernicToolchainFile + "\"" +
           " \"-DCMAKE_MAKE_PROGRAM=" + ninja.path + "\"" + " \"-DDEKI_GXX16=" + gcc.path + "\"" +
           EditorSettings::GetCMakeLocationArgs();
}

bool AnbernicBuilder::GenerateBuildFiles(const std::string& projectPath, const PlatformConfig& config,
                                         const std::vector<std::string>& packageDefines)
{
    const fs::path buildDir = BuildDirectoryFor(projectPath, config.id);
    std::error_code ec;
    fs::create_directories(buildDir, ec);
    if (ec)
    {
        DEKI_LOG_ERROR("AnbernicBuilder: cannot create %s: %s", buildDir.string().c_str(), ec.message().c_str());
        return false;
    }

    const std::vector<std::string> problems = ValidatePlatform(config);
    for (const auto& problem : problems)
    {
        DEKI_LOG_ERROR("AnbernicBuilder: platform '%s': %s", config.id.c_str(), problem.c_str());
    }
    if (!problems.empty())
    {
        return false;
    }

    // The toolchain file. CMake reads it on the first configure only, so a
    // changed one (other CPU flags, a moved toolchain) needs a fresh cache:
    // otherwise the build silently keeps the old compiler settings.
    const fs::path toolchainFile = buildDir / kAnbernicToolchainFile;
    const std::string toolchain = ToolchainFileText(config, CompilerBinDir());
    {
        std::ifstream in(toolchainFile, std::ios::binary);
        const std::string before((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (in && before != toolchain)
        {
            DEKI_LOG_EDITOR("AnbernicBuilder: the toolchain settings changed, so %s configures from scratch",
                            config.id.c_str());
            fs::remove(buildDir / "build" / "CMakeCache.txt", ec);
            fs::remove_all(buildDir / "build" / "CMakeFiles", ec);
        }
    }
    if (!CMakeGen::WriteIfChanged(toolchainFile, toolchain))
    {
        DEKI_LOG_ERROR("AnbernicBuilder: cannot write %s", toolchainFile.string().c_str());
        return false;
    }

    CMakeGen::ExecutableCMakeOptions options;
    options.builderName = "AnbernicBuilder";
    options.kindLabel = "Anbernic, cross-compiled for 64-bit ARM Linux";
    options.codegenUnitPrefix = "anbernic";
    options.allInstalledPackages = false;
    options.engineLogsAlways = false;
    options.enableLogging = m_BuildOptions.enableLogging;
    options.enableInternalLogging = m_BuildOptions.enableInternalLogging;
    options.development = m_BuildOptions.development;
    options.platformFlagsOwnOptimisation = true;

    std::string error;
    if (!CMakeGen::GenerateExecutableCMakeLists(projectPath, buildDir.string(), config, packageDefines, options, error))
    {
        DEKI_LOG_ERROR("AnbernicBuilder: cannot generate the build for platform '%s': %s", config.id.c_str(),
                       error.c_str());
        return false;
    }
    return true;
}

// ============================================================================
// Build, clean
// ============================================================================

void AnbernicBuilder::Build(const std::string& projectPath, BuildOutputCallback outputCallback,
                            BuildProgressCallback progressCallback)
{
    RunOnBuildThread([this, projectPath, outputCallback, progressCallback]()
                     { DoBuild(projectPath, outputCallback, progressCallback); });
}

void AnbernicBuilder::Clean(const std::string& projectPath, BuildOutputCallback outputCallback,
                            BuildProgressCallback progressCallback)
{
    RunOnBuildThread([this, projectPath, outputCallback, progressCallback]()
                     { DoClean(projectPath, outputCallback, progressCallback); });
}

void AnbernicBuilder::Report(BuildState state, const std::string& text, float value,
                             const BuildProgressCallback& progress)
{
    SetProgress(state, text, value);
    if (progress)
    {
        progress(GetProgress());
    }
}

void AnbernicBuilder::Fail(const std::string& error, const BuildOutputCallback& out,
                           const BuildProgressCallback& progress)
{
    if (out)
    {
        out(error, true);
    }
    SetError(error);
    if (progress)
    {
        progress(GetProgress());
    }
}

int AnbernicBuilder::Run(const std::string& command, const std::string& workDir, const BuildOutputCallback& out)
{
    return RunShellCommand(
        command, workDir,
        [&out](const std::string& line)
        {
            if (out)
            {
                const bool isError = line.find("error") != std::string::npos ||
                                     line.find("Error") != std::string::npos ||
                                     line.find("FAILED") != std::string::npos;
                out(line, isError);
            }
        },
        &m_CancelRequested);
}

bool AnbernicBuilder::PackRuntime(const std::string& buildDir, const std::string& packageDir,
                                  const BuildOutputCallback& out, std::string& error)
{
    const std::string prefix = m_PlatformConfig.Option("toolchainPrefix");
    const std::string tools = CompilerBinDir() + "/" + prefix;
    const fs::path runtime = fs::path(buildDir) / "runtime";
    const fs::path launcherDir = fs::path(buildDir) / "launcher";
    std::error_code ec;
    fs::remove_all(runtime, ec);
    fs::create_directories(runtime, ec);
    if (!ec)
    {
        fs::create_directories(launcherDir, ec);
    }
    if (ec)
    {
        error = "cannot create " + runtime.string() + ": " + ec.message();
        return false;
    }

    // The C library, stripped: the toolchain's copies keep their debug
    // information, 13 MB against 2.6 MB.
    std::string strip = "\"" + tools + "strip" + kAnbernicHostExe + "\" --strip-unneeded";
    for (const std::string& name : RuntimeLibraryNames())
    {
        const fs::path from = FindRuntimeLibrary(CompilerBinDir(), prefix, name);
        if (from.empty())
        {
            error = name + " is not in the Arm GNU Toolchain; install it again from the Build panel";
            return false;
        }
        fs::copy_file(from, runtime / name, fs::copy_options::overwrite_existing, ec);
        if (ec)
        {
            error = "cannot copy " + from.string() + ": " + ec.message();
            return false;
        }
        strip += " \"" + AnbernicCMakePath((runtime / name).string()) + "\"";
    }
    if (Run(strip, buildDir, out) != 0)
    {
        error = "strip failed on the C library; the lines above say why";
        return false;
    }

    // The starter: static, so it runs whatever C library the firmware has.
    const fs::path source = fs::path(packageDir) / "resources" / "launcher" / "DekiLauncher.cc";
    if (!fs::is_regular_file(source, ec))
    {
        error = source.string() + " is missing; reinstall the deki-anbernic-boards package";
        return false;
    }
    const fs::path launcher = launcherDir / "DekiGame";
    const std::string compile = "\"" + tools + "g++" + kAnbernicHostExe + "\" -static -Os -s " +
                                m_PlatformConfig.Option("cpuFlags") + " -o \"" + AnbernicCMakePath(launcher.string()) +
                                "\" \"" + AnbernicCMakePath(source.string()) + "\"";
    if (Run(compile, buildDir, out) != 0 || !AnbernicIsArm64Elf(launcher))
    {
        error = "the starter (" + source.filename().string() + ") did not build; the lines above say why";
        return false;
    }
    return true;
}

void AnbernicBuilder::DoBuild(const std::string& projectPath, BuildOutputCallback out, BuildProgressCallback progress)
{
    Report(BuildState::Building, "Checking the toolchain...", 0.0f, progress);
    m_HostTools.Rescan();
    if (!IsToolchainInstalled())
    {
        Fail("The Anbernic toolchain is not ready: " + GetToolchainStatus(), out, progress);
        return;
    }

    const std::string buildDir = GetBuildDirectory(projectPath);
    if (out)
    {
        out("Building " + m_PlatformConfig.displayName + " in " + buildDir, false);
    }

    Report(BuildState::Building, "Generating build files...", 0.05f, progress);
    if (!GenerateBuildFiles(projectPath, m_PlatformConfig, m_PackageDefines))
    {
        Fail("Could not generate the build files; the Console says why.", out, progress);
        return;
    }

    Report(BuildState::Building, "Configuring...", 0.1f, progress);
    int code = Run(ConfigureCommand(buildDir), buildDir, out);
    if (m_CancelRequested)
    {
        Fail("Build cancelled", out, progress);
        return;
    }
    if (code != 0)
    {
        Fail("CMake configure failed (exit code " + std::to_string(code) + "); the lines above say why.", out,
             progress);
        return;
    }

    Report(BuildState::Building, "Compiling...", 0.3f, progress);
    code = Run("\"" + m_HostTools.Find("cmake").path + "\" --build build", buildDir, out);
    if (m_CancelRequested)
    {
        Fail("Build cancelled", out, progress);
        return;
    }
    if (code != 0)
    {
        Fail("The build failed (exit code " + std::to_string(code) + "); the lines above say why.", out, progress);
        return;
    }

    const fs::path executable = fs::path(buildDir) / "build" / "bin" / "Release" / "DekiGame";
    if (!AnbernicIsArm64Elf(executable))
    {
        Fail(executable.string() +
                 " is not a 64-bit ARM Linux executable, so the cross compiler was not used. Clean the "
                 "build and build again.",
             out, progress);
        return;
    }

    // The app, from the build and the boot payload the editor exported.
    Report(BuildState::Building, "Packing the app...", 0.95f, progress);
    std::string packageDir;
    for (const auto& pkg : CMakeGen::ScanPackageManifests(projectPath))
    {
        if (pkg.id == "deki-anbernic-boards")
        {
            packageDir = (fs::path(GetPackagesDirectory(projectPath)) / pkg.dirName).string();
        }
    }
    StockAppSources sources;
    if (!m_PlatformConfig.OptionBool("static"))
    {
        std::string error;
        if (packageDir.empty() || !PackRuntime(buildDir, packageDir, out, error))
        {
            Fail("Could not pack the game's C library: " +
                     (packageDir.empty() ? "deki-anbernic-boards is not installed" : error),
                 out, progress);
            return;
        }
        sources.runtime = fs::path(buildDir) / "runtime";
        sources.launcher = fs::path(buildDir) / "launcher" / "DekiGame";
    }
    sources.executable = executable;
    sources.payload = GetBootPayloadDirectory(projectPath);
    sources.icon = fs::path(packageDir) / "resources" / "apps" / "icon.png";
    sources.label = ProjectName(projectPath);
    sources.folder = StockAppFolderName(sources.label);
    sources.projectId = StockAppProjectId(projectPath);
    std::string error;
    if (packageDir.empty() || !AssembleStockApp(sources, fs::path(buildDir) / "APPS", error))
    {
        Fail("Could not pack the app: " + (packageDir.empty() ? "deki-anbernic-boards is not installed" : error), out,
             progress);
        return;
    }
    if (out)
    {
        out("App: " + (fs::path(buildDir) / "APPS").generic_string() + " (" + sources.folder + ".sh and " +
                sources.folder + "/)",
            false);
        out("Install puts it on the SD card; or copy what is in APPS/ into Roms/APPS/ on the card yourself.", false);
    }

    // The app as the Deki store takes it, once it has an id.
    StoreAppDescription description;
    description.id = m_PlatformConfig.Option("appId");
    if (description.id.empty())
    {
        if (out)
        {
            out("No zip for the Deki store: give the app an id in the platform's Store section to make one.", false);
        }
    }
    else
    {
        description.name = sources.label;
        description.version = m_PlatformConfig.Option("appVersion", "0.1.0");
        description.versionCode = AnbernicVersionCode(m_PlatformConfig.Option("appVersionCode", "1"));
        description.target = AnbernicStoreTarget(m_PlatformConfig);
        description.screenWidth = m_PlatformConfig.screenWidth;
        description.screenHeight = m_PlatformConfig.screenHeight;
        if (!IsStoreAppId(description.id) || !IsStoreAppVersion(description.version) || description.versionCode == 0 ||
            description.target.empty())
        {
            Fail("The Store section is not right (app id, version, version code); the platform's settings say what "
                 "is wrong.",
                 out, progress);
            return;
        }
        const fs::path zipPath = fs::path(buildDir) / "store" / (sources.folder + ".zip");
        if (!AnbernicDeviceNeeds(projectPath, m_PlatformConfig, m_PackageDefines, description.needs, error) ||
            !WriteStoreZip(fs::path(buildDir) / "APPS" / sources.folder, sources.icon, description, zipPath, error))
        {
            Fail("Could not make the zip for the Deki store: " + error, out, progress);
            return;
        }
        if (out)
        {
            out("Deki store: " + zipPath.generic_string() + " (" + description.id + " " + description.version +
                    ", version code " + std::to_string(description.versionCode) + ")",
                false);
        }
    }
    Report(BuildState::Completed, "Build succeeded", 1.0f, progress);
}

void AnbernicBuilder::DoClean(const std::string& projectPath, BuildOutputCallback out, BuildProgressCallback progress)
{
    Report(BuildState::Building, "Cleaning...", 0.0f, progress);
    const fs::path buildDir = GetBuildDirectory(projectPath);
    std::error_code ec;
    for (const char* sub : { "build", "APPS" })
    {
        const fs::path dir = buildDir / sub;
        if (!fs::exists(dir, ec))
        {
            continue;
        }
        fs::remove_all(dir, ec);
        if (ec)
        {
            Fail("Clean failed: cannot remove " + dir.string() + ": " + ec.message(), out, progress);
            return;
        }
        if (out)
        {
            out("Removed: " + dir.string(), false);
        }
    }
    Report(BuildState::Completed, "Clean succeeded", 1.0f, progress);
}

// ============================================================================
// Deploy: install on the SD card
// ============================================================================

std::vector<DeployTarget> AnbernicBuilder::EnumerateDeployTargets() const
{
    std::vector<DeployTarget> targets = FindAnbernicCards();
    SshTarget ssh;
    if (SshTargetOf(m_PlatformConfig, ssh))
    {
        targets.push_back({ SshTargetId(ssh), m_PlatformConfig.displayName + " over Wi-Fi (" + ssh.host + ")" });
    }
    return targets;
}

void AnbernicBuilder::Deploy(const std::string& projectPath, const std::string& deployTargetId,
                             BuildOutputCallback outputCallback, BuildProgressCallback progressCallback)
{
    // Over Wi-Fi: "ssh:user@host", the platform's or one given.
    SshTarget ssh;
    if (ParseSshTarget(deployTargetId, ssh))
    {
        RunOnBuildThread([this, projectPath, ssh, outputCallback, progressCallback]()
                         { DoDeployOverSsh(projectPath, ssh, outputCallback, progressCallback); });
        return;
    }

    // Only a card that is listed: an id from somewhere else could name any
    // folder, and an install deletes the app it replaces.
    const std::vector<DeployTarget> cards = FindAnbernicCards();
    std::string cardId = deployTargetId;
    std::string problem;
    if (cardId.empty())
    {
        if (cards.size() == 1)
        {
            cardId = cards.front().id;
        }
        else if (cards.empty())
        {
            problem = "No Anbernic SD card found. Put the handheld's SD card in a card reader and try again; a "
                      "stock firmware card has Roms/APPS/ at its top.";
        }
        else
        {
            problem = "More than one Anbernic SD card is connected; choose one:";
            for (const auto& c : cards)
            {
                problem += " " + c.id;
            }
        }
    }
    else
    {
        // As the card is listed, however it was written ("E:\" is "E:").
        const auto card = std::find_if(cards.begin(), cards.end(),
                                       [&](const DeployTarget& c) { return NamesAnbernicCard(cardId, c.id); });
        if (card == cards.end())
        {
            problem = "'" + cardId + "' is not a connected Anbernic SD card (a removable drive with Roms/APPS/).";
            if (!cards.empty())
            {
                problem += " Connected:";
                for (const auto& c : cards)
                {
                    problem += " " + c.id;
                }
            }
        }
        else
        {
            cardId = card->id;
        }
    }

    if (!problem.empty())
    {
        // Reported through the same path as a deploy that started, so the
        // Build panel and build_status show it.
        RunOnBuildThread([this, problem, outputCallback, progressCallback]()
                         { Fail(problem, outputCallback, progressCallback); });
        return;
    }
    RunOnBuildThread([this, projectPath, cardId, outputCallback, progressCallback]()
                     { DoDeploy(projectPath, cardId, outputCallback, progressCallback); });
}

void AnbernicBuilder::DoDeployOverSsh(const std::string& projectPath, const SshTarget& target, BuildOutputCallback out,
                                      BuildProgressCallback progress)
{
    const std::string folder = StockAppFolderName(ProjectName(projectPath));
    const fs::path apps = fs::path(GetBuildDirectory(projectPath)) / "APPS";
    const std::string card = SshCardOf(m_PlatformConfig);
    Report(BuildState::Deploying, "Installing on " + target.host + "...", 0.0f, progress);
    if (out)
    {
        out("Installing " + folder + " in " + card + "/Roms/APPS on " + target.user + "@" + target.host, false);
    }
    std::string error;
    const bool ok = InstallStockAppOverSsh(
        apps, target, card, folder, out, [&](float value, const std::string& text)
        { Report(BuildState::Deploying, text, value, progress); }, &m_CancelRequested, error);
    if (!ok)
    {
        Fail("Install failed: " + error, out, progress);
        return;
    }
    if (out)
    {
        out("Installed " + folder + " on " + target.host + ". It is in the handheld's Apps list as " + folder +
                "; if it was already open there, quit it with Menu and start it again.",
            false);
    }
    Report(BuildState::Completed, "Installed on " + target.host, 1.0f, progress);
}

void AnbernicBuilder::DoDeploy(const std::string& projectPath, const std::string& cardId, BuildOutputCallback out,
                               BuildProgressCallback progress)
{
    const std::string folder = StockAppFolderName(ProjectName(projectPath));
    const fs::path apps = fs::path(GetBuildDirectory(projectPath)) / "APPS";
    const fs::path card = AnbernicCardRoot(cardId);
    Report(BuildState::Deploying, "Installing on " + cardId + "...", 0.0f, progress);
    if (out)
    {
        out("Installing " + folder + " in Roms/APPS on " + cardId, false);
    }

    std::string error;
    const bool ok = InstallStockApp(
        apps, card, folder, out, [&](float value, const std::string& text)
        { Report(BuildState::Deploying, text, value, progress); }, &m_CancelRequested, error);
    if (!ok)
    {
        Fail("Install failed: " + error, out, progress);
        return;
    }
    if (out)
    {
        out("Installed Roms/APPS/" + folder + ".sh and " + folder + "/ on " + cardId +
                ". Eject the card safely before taking it out; the game is in the handheld's Apps list as " + folder +
                ".",
            false);
        // A rename gives the app a new name; the old one is the player's to
        // remove, as it may hold the game's saves.
        for (const std::string& old : EarlierAppsOfProject(card, StockAppProjectId(projectPath), folder))
        {
            out("Roms/APPS/" + old +
                    " on the card is this project's app under an earlier name, left as it is (it "
                    "may hold the game's saves). Delete it and " +
                    old + ".sh from the card if it is no longer wanted.",
                false);
        }
    }
    Report(BuildState::Completed, "Installed on " + cardId, 1.0f, progress);
}

}  // namespace DekiEditor

// ---------------------------------------------------------------------------
// Builder plugin entry points
//
// In editor/, so the editor-side package DLL exports them and a game build,
// which leaves editor/ out, does not.
// ---------------------------------------------------------------------------

#include <deki-editor/build/BuilderPlugin.h>

extern "C"
{
    DEKI_BUILDER_API const DekiBuilderAbi* DekiBuilderGetAbi(void)
    {
        static const DekiBuilderAbi kAbi =
            DekiBuilderThisAbi(static_cast<uint32_t>(sizeof(DekiEditor::PlatformConfig)),
                               static_cast<uint32_t>(sizeof(DekiEditor::CMakeGen::PackageEntry)));
        return &kAbi;
    }

    DEKI_BUILDER_API const char* DekiBuilderGetName(void)
    {
        return "Anbernic Builder";
    }

    DEKI_BUILDER_API const char* DekiBuilderGetVersion(void)
    {
        return "1.0.0";
    }

    DEKI_BUILDER_API int DekiBuilderGetBuilderCount(void)
    {
        return 1;
    }

    DEKI_BUILDER_API DekiEditor::ITargetBuilder* DekiBuilderCreateBuilder(int index)
    {
        return index == 0 ? new DekiEditor::AnbernicBuilder() : nullptr;
    }

    DEKI_BUILDER_API void DekiBuilderDestroyBuilder(DekiEditor::ITargetBuilder* builder)
    {
        delete builder;  // in THIS module: its vtable and operator delete live here
    }

}  // extern "C"
