// What the Anbernic builder writes and does without an Anbernic, a cross compiler or
// an SD card: the toolchain file and the CMake it generates from the shipped
// platform, the stock firmware app it packs, the cards it finds and how it
// installs on one (fake folders here), and that the framework id hands
// anbernic_rg40xx_h to it rather than to the desktop builder.
//
// A mistake here shows up on the handheld as a game the Apps list does not
// show, a game built for the wrong CPU, or an install that deleted something
// else on the card, so it is worth pinning.

#include <gtest/gtest.h>

#include "editor/AnbernicBuilder.h"
#include "editor/StockApp.h"

#include <nlohmann/json.hpp>

#include <deki-editor/build/BuilderDispatch.h>
#include <deki-editor/build/PlatformConfig.h>
#include <deki/LogSystem.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace DekiEditor;
namespace fs = std::filesystem;

namespace
{

const fs::path kPackage = DEKI_ANBERNIC_BOARDS_DIR;

std::string Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

void Write(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

bool Contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

size_t Count(const std::string& text, const std::string& part)
{
    size_t n = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
    {
        ++n;
    }
    return n;
}

size_t EntriesIn(const fs::path& dir)
{
    size_t n = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(dir))
    {
        ++n;
    }
    return n;
}

PlatformConfig Rg40xxH()
{
    PlatformConfig config;
    EXPECT_TRUE(
        PlatformFromJson(Read(kPackage / "platforms" / "anbernic_rg40xx_h" / "anbernic_rg40xx_h.json"), config));
    return config;
}

// A folder of its own per test, removed afterwards.
class TempDir
{
public:
    TempDir()
    {
        m_Path = fs::temp_directory_path() /
                 ("deki-anbernic-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(m_Path);
        fs::create_directories(m_Path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(m_Path, ec);
    }
    const fs::path& Path() const { return m_Path; }

private:
    fs::path m_Path;
};

// Only the framework matters to the dispatcher.
class StubBuilder : public ITargetBuilder
{
public:
    explicit StubBuilder(std::string framework)
        : m_Framework(std::move(framework))
    {
    }

    const char* GetName() const override { return "Stub"; }
    std::string GetFrameworkId() const override { return m_Framework; }
    void Build(const std::string&, BuildOutputCallback, BuildProgressCallback) override {}
    bool SupportsDeploy() const override { return false; }
    void Clean(const std::string&, BuildOutputCallback, BuildProgressCallback) override {}
    void Cancel() override {}
    bool IsBuilding() const override { return false; }
    BuildState GetState() const override { return BuildState::Idle; }
    BuildProgress GetProgress() const override { return {}; }
    void SetBuildOptions(const BuildOptions&) override {}
    const BuildOptions& GetBuildOptions() const override { return m_Options; }
    void SetPlatformConfig(const PlatformConfig&) override {}
    void ClearPlatformConfig() override {}
    void SetPackageDefines(const std::vector<std::string>&) override {}
    bool IsToolchainInstalled() const override { return true; }
    std::string GetToolchainStatus() const override { return "stub"; }
    std::string GetEnginePath(const std::string&) const override { return ""; }
    bool GenerateBuildFiles(const std::string&, const PlatformConfig&, const std::vector<std::string>&) override
    {
        return true;
    }
    std::string GetBuildDirectory(const std::string&) const override { return ""; }
    std::string GetBootPayloadDirectory(const std::string&) const override { return ""; }
    std::string GetPlatformKey() const override { return m_Framework; }

private:
    std::string m_Framework;
    BuildOptions m_Options;
};

}  // namespace

// --- The shipped platform and dispatch ---

TEST(AnbernicBuilder, TheShippedPlatformIsTheAnbernicBuildersAndValid)
{
    const PlatformConfig config = Rg40xxH();
    EXPECT_EQ(config.id, "anbernic_rg40xx_h");
    EXPECT_EQ(config.framework, "anbernic");
    EXPECT_EQ(config.screenWidth, 640);
    EXPECT_EQ(config.screenHeight, 480);
    AnbernicBuilder builder;
    for (const auto& problem : builder.ValidatePlatform(config))
    {
        ADD_FAILURE() << problem;
    }
    // The platform's flags are the build's only optimisation (see the
    // generated CMake below), so it names exactly one -O.
    EXPECT_EQ(std::count_if(config.cxxFlags.begin(), config.cxxFlags.end(),
                            [](const std::string& f) { return f.rfind("-O", 0) == 0; }),
              1);
    // Logging is the build options' choice, not the platform's.
    EXPECT_EQ(std::find(config.defines.begin(), config.defines.end(), "DEKI_LOG_ENABLED"), config.defines.end());
}

TEST(AnbernicBuilder, TheFrameworkIdPicksItOverTheDesktopBuilder)
{
    // anbernic_rg40xx_h provides hosted, as the simulator does; only the
    // framework decides, so the desktop builder never builds it.
    AnbernicBuilder anbernic;
    StubBuilder native("native");
    StubBuilder espidf("espidf");
    const std::vector<ITargetBuilder*> all{ &native, &espidf, &anbernic };
    EXPECT_EQ(SelectBuilder(all, Rg40xxH().framework), &anbernic);
    EXPECT_EQ(SelectBuilder(all, "native"), &native);
}

TEST(AnbernicBuilder, APrefixItDoesNotInstallOrAnOddCpuFlagIsRefused)
{
    AnbernicBuilder builder;
    // The 32-bit toolchain a Miyoo uses is not the one this builder installs.
    PlatformConfig other = Rg40xxH();
    other.SetOption("toolchainPrefix", "arm-none-linux-gnueabihf-");
    EXPECT_FALSE(builder.ValidatePlatform(other).empty());

    PlatformConfig none = Rg40xxH();
    none.SetOption("toolchainPrefix", "");
    EXPECT_FALSE(builder.ValidatePlatform(none).empty());

    // cpuFlags land in the toolchain file between quotes.
    for (const char* bad : { "-mcpu=cortex-a53 \"; message(x)", "-mcpu=${X}", "mcpu=cortex-a53", "-O2;-g" })
    {
        PlatformConfig c = Rg40xxH();
        c.SetOption("cpuFlags", bad);
        EXPECT_FALSE(builder.ValidatePlatform(c).empty()) << bad;
    }
}

TEST(AnbernicBuilder, ThePlatformIsDescribedFromItsOptions)
{
    AnbernicBuilder builder;
    const auto rows = builder.DescribePlatform(Rg40xxH());
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_EQ(rows[0].first, "Toolchain");
    EXPECT_EQ(rows[0].second, std::string("aarch64-none-linux-gnu- (Arm GNU ") + kAnbernicCompilerVersion + ")");
    EXPECT_EQ(rows[1].first, "CPU");
    EXPECT_EQ(rows[1].second, "-mcpu=cortex-a53");
    EXPECT_EQ(rows[2].first, "Linking");
    EXPECT_EQ(rows[2].second, "dynamic, with its own C library in runtime/");
    EXPECT_EQ(rows[3].first, "Output");
    EXPECT_EQ(rows[3].second, "App in Roms/APPS (stock firmware)");
    EXPECT_EQ(rows[4].first, "Install over Wi-Fi");
    EXPECT_EQ(rows[4].second, "off") << "the shipped platform has no address";
    EXPECT_EQ(rows[5].first, "Deki store");
    EXPECT_EQ(rows[5].second, "off") << "the shipped platform has no app id";
    EXPECT_TRUE(Contains(builder.GetDescription(), "stock firmware"));
}

TEST(AnbernicBuilder, TheStoreSettingsAreChecked)
{
    AnbernicBuilder builder;
    PlatformConfig good = Rg40xxH();
    good.SetOption("appId", "com.example.game");
    good.SetOption("appVersion", "1.2.0");
    good.SetOption("appVersionCode", "3");
    EXPECT_TRUE(builder.ValidatePlatform(good).empty());
    const auto rows = builder.DescribePlatform(good);
    EXPECT_EQ(rows.back().second, "com.example.game 1.2.0");

    for (const auto& [key, bad] : std::vector<std::pair<std::string, std::string>>{ { "appId", "Com.Example.Game" },
                                                                                    { "appId", "nodots" },
                                                                                    { "appId", "com..game" },
                                                                                    { "appId", "com.game-" },
                                                                                    { "appVersion", "1.0 beta" },
                                                                                    { "appVersion", "-1" },
                                                                                    { "appVersionCode", "0" },
                                                                                    { "appVersionCode", "2000000001" },
                                                                                    { "appVersionCode", "1.5" },
                                                                                    { "appVersionCode", "x" } })
    {
        PlatformConfig c = good;
        c.SetOption(key, bad);
        EXPECT_FALSE(builder.ValidatePlatform(c).empty()) << key << " " << bad;
    }
}

TEST(AnbernicBuilder, AnAddressOffersTheHandheldOverWiFi)
{
    PlatformConfig config = Rg40xxH();
    SshTarget target;
    EXPECT_FALSE(AnbernicBuilder::SshTargetOf(config, target));
    EXPECT_EQ(AnbernicBuilder::SshCardOf(config), "/mnt/mmc");

    config.SetOption("sshHost", "192.168.0.133");
    ASSERT_TRUE(AnbernicBuilder::SshTargetOf(config, target));
    EXPECT_EQ(target.user, "root");
    EXPECT_EQ(target.host, "192.168.0.133");

    AnbernicBuilder builder;
    builder.SetPlatformConfig(config);
    bool offered = false;
    for (const DeployTarget& t : builder.EnumerateDeployTargets())
    {
        offered = offered || t.id == "ssh:root@192.168.0.133";
    }
    EXPECT_TRUE(offered);
    EXPECT_EQ(builder.DescribePlatform(config)[4].second, "root@192.168.0.133");

    config.SetOption("sshHost", "192.168.0.133; reboot");
    EXPECT_FALSE(AnbernicBuilder::SshTargetOf(config, target));
    EXPECT_FALSE(builder.ValidatePlatform(config).empty());
}

// --- The toolchain file and the configure line ---

TEST(AnbernicBuilder, TheToolchainFileComesFromTheFrameworkOptions)
{
    const std::string text = AnbernicBuilder::ToolchainFileText(Rg40xxH(), "C:\\tc\\bin");
    EXPECT_TRUE(Contains(text, "set(CMAKE_SYSTEM_NAME Linux)\n"));
    EXPECT_TRUE(Contains(text, "set(CMAKE_SYSTEM_PROCESSOR aarch64)\n"));
    EXPECT_TRUE(Contains(text, "set(_DEKI_TOOLS \"C:/tc/bin/aarch64-none-linux-gnu-\")\n"));
#ifdef _WIN32
    EXPECT_TRUE(Contains(text, "set(CMAKE_CXX_COMPILER \"${_DEKI_TOOLS}g++.exe\")\n"));
#else
    EXPECT_TRUE(Contains(text, "set(CMAKE_CXX_COMPILER \"${_DEKI_TOOLS}g++\")\n"));
#endif
    const std::string cpu = "-mcpu=cortex-a53";
    EXPECT_TRUE(Contains(text, "set(CMAKE_C_FLAGS_INIT \"" + cpu + "\")\n"));
    EXPECT_TRUE(Contains(text, "set(CMAKE_CXX_FLAGS_INIT \"" + cpu + "\")\n"));
    // The shipped platform shares the C library, so the game can load the
    // GPU's driver, and keeps the C++ library in the game.
    EXPECT_TRUE(Contains(text, "set(CMAKE_EXE_LINKER_FLAGS_INIT \"-static-libstdc++ -static-libgcc\")\n"));
    EXPECT_FALSE(Contains(text, "\"-static\""));
    EXPECT_TRUE(Contains(text, "set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)\n"));
    // No optimisation here: that is the platform's cxxFlags, once.
    EXPECT_FALSE(Contains(text, "-O"));

    PlatformConfig fullyStatic = Rg40xxH();
    fullyStatic.SetOptionBool("static", true);
    EXPECT_TRUE(Contains(AnbernicBuilder::ToolchainFileText(fullyStatic, "/tc/bin"),
                         "set(CMAKE_EXE_LINKER_FLAGS_INIT \"-static\")\n"));
}

TEST(AnbernicBuilder, AStaticGameWithOpenGLIsRefused)
{
    // A static game cannot load the GPU's driver, which brings the firmware's
    // own C library.
    AnbernicBuilder builder;
    PlatformConfig config = Rg40xxH();
    ASSERT_TRUE(config.Capabilities().count("opengl")) << "the shipped platform offers the GPU";
    config.SetOptionBool("static", true);
    const auto problems = builder.ValidatePlatform(config);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(Contains(problems[0], "static")) << problems[0];

    config.provides.erase(std::remove(config.provides.begin(), config.provides.end(), "opengl"),
                          config.provides.end());
    EXPECT_TRUE(builder.ValidatePlatform(config).empty()) << "static without the GPU is fine";
}

TEST(AnbernicBuilder, TheCLibraryIsFoundInTheToolchain)
{
    const auto& names = AnbernicBuilder::RuntimeLibraryNames();
    ASSERT_FALSE(names.empty());
    EXPECT_EQ(names[0], "ld-linux-aarch64.so.1") << "the loader comes first";
    EXPECT_NE(std::find(names.begin(), names.end(), "libc.so.6"), names.end());

    // The Arm GNU Toolchain's layout: the loader in libc/lib, the rest in
    // libc/lib64.
    TempDir dir;
    const fs::path libc = dir.Path() / "tc" / "aarch64-none-linux-gnu" / "libc";
    Write(libc / "lib" / "ld-linux-aarch64.so.1", "loader");
    Write(libc / "lib64" / "libc.so.6", "libc");
    fs::create_directories(dir.Path() / "tc" / "bin");
    const std::string bin = (dir.Path() / "tc" / "bin").string();
    EXPECT_EQ(Read(AnbernicBuilder::FindRuntimeLibrary(bin, "aarch64-none-linux-gnu-", "ld-linux-aarch64.so.1")),
              "loader");
    EXPECT_EQ(Read(AnbernicBuilder::FindRuntimeLibrary(bin, "aarch64-none-linux-gnu-", "libc.so.6")), "libc");
    EXPECT_TRUE(AnbernicBuilder::FindRuntimeLibrary(bin, "aarch64-none-linux-gnu-", "libm.so.6").empty());
}

TEST(AnbernicBuilder, ItConfiguresWithNinjaForReleaseAndItsOwnToolchainFile)
{
    AnbernicBuilder builder;
    const std::string line = builder.ConfigureCommand("C:\\p\\generated\\build\\anbernic_rg40xx_h");
    EXPECT_TRUE(Contains(line, " -G Ninja "));
    EXPECT_TRUE(Contains(line, " -DCMAKE_BUILD_TYPE=Release"));
    EXPECT_TRUE(Contains(line, "\"-DCMAKE_TOOLCHAIN_FILE=C:/p/generated/build/anbernic_rg40xx_h/toolchain.cmake\""));
    EXPECT_TRUE(Contains(line, "-DCMAKE_MAKE_PROGRAM="));
    EXPECT_TRUE(Contains(line, "-DDEKI_GXX16="));
    EXPECT_TRUE(Contains(line, "-DDEKI_ENGINE_PATH="));
}

TEST(AnbernicBuilder, TheHostToolsGccVersionIsReadFromDumpVersion)
{
    EXPECT_EQ(AnbernicHostTools::GccMajor("16.1.0"), 16);
    EXPECT_EQ(AnbernicHostTools::GccMajor("15"), 15);
    EXPECT_EQ(AnbernicHostTools::GccMajor("gcc"), -1);
    EXPECT_EQ(AnbernicHostTools::GccMajor(""), -1);
}

// --- The generated CMake ---

namespace
{

class AnbernicBuildFilesTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const fs::path p = m_Dir.Path();
        Write(p / "deki.json", R"({"name":"My Game!","engine":"deki"})");
        Write(p / "deki-packages.json", R"({"packages":{}})");
        fs::create_directories(p / "src");
        fs::create_directories(p / "assets");
        AddPackage("deki-anbernic-boards", "DEKI_PACKAGE_ANBERNIC", R"(["anbernic"])", R"(["deki-input"])");
        AddPackage("deki-desktop-integration", "DEKI_PACKAGE_DESKTOP_HAL", R"(["hosted"])", "[]");
        AddPackage("deki-sdl3-integration", "DEKI_PACKAGE_SDL3", R"(["sdl3"])", "[]");
        AddPackage("deki-esp32-integration", "DEKI_PACKAGE_ESP32_HAL", R"(["esp32"])", "[]");
    }

    void AddPackage(const std::string& id, const std::string& define, const std::string& platformRequires,
                    const std::string& requires_)
    {
        const fs::path dir = m_Dir.Path() / "packages" / id;
        Write(dir / "package.json", "{\"id\":\"" + id + "\",\"buildDefine\":\"" + define + "\",\"platformRequires\":" +
                                        platformRequires + ",\"requires\":" + requires_ + "}");
        Write(dir / "package.cmake", "set(PACKAGE_PREFIX \"X\")\n");
    }

    std::string Generate(const PlatformConfig& config, const std::vector<std::string>& defines,
                         const BuildOptions& options = {})
    {
        builder.SetBuildOptions(options);
        EXPECT_TRUE(builder.GenerateBuildFiles(m_Dir.Path().string(), config, defines));
        return Read(AnbernicBuilder::BuildDirectoryFor(m_Dir.Path().string(), config.id) / "CMakeLists.txt");
    }

    AnbernicBuilder builder;
    TempDir m_Dir;
};

}  // namespace

TEST_F(AnbernicBuildFilesTest, OnlyThePlatformsPackagesAreCompiled)
{
    // Asked for SDL3 and ESP32 too, as a project with those scenes would be:
    // the platform's capabilities leave them out, and its requiresPackages
    // bring the Anbernic package in even though no define named it.
    const std::string cmake = Generate(Rg40xxH(), { "DEKI_PACKAGE_SDL3", "DEKI_PACKAGE_ESP32_HAL" });
    EXPECT_TRUE(Contains(cmake, "\"${DEKI_PROJECT_ROOT}/packages/deki-anbernic-boards/package.cmake\""));
    // The desktop package is installed but not built in: nothing the Anbernic
    // needs is in it, the game's entry being the engine's.
    EXPECT_FALSE(Contains(cmake, "deki-desktop-integration"));
    EXPECT_FALSE(Contains(cmake, "deki-sdl3-integration"));
    EXPECT_FALSE(Contains(cmake, "deki-esp32-integration"));
    EXPECT_FALSE(Contains(cmake, "packages/*/package.cmake"));
    EXPECT_FALSE(Contains(cmake, "SDL3::"));
    EXPECT_TRUE(Contains(cmake, "    DEKI_PACKAGE_ANBERNIC\n"));
    // The game's main() is the engine's, linked whatever packages it has.
    EXPECT_TRUE(Contains(cmake, "target_link_libraries(DekiGame PRIVATE deki-engine-hosted deki-engine-core"));
    EXPECT_TRUE(Contains(cmake, "    DEKI_HOSTED\n"));
    EXPECT_FALSE(Contains(cmake, "SIMULATOR"));
    EXPECT_TRUE(Contains(cmake, "\"DEKI_SCREEN_WIDTH=640\""));
    EXPECT_TRUE(Contains(cmake, "\"DEKI_SCREEN_HEIGHT=480\""));
    EXPECT_TRUE(Contains(cmake, "UNIT_PREFIX \"anbernic\""));
}

TEST_F(AnbernicBuildFilesTest, ThePlatformsFlagsAreTheOnlyOptimisation)
{
    const std::string cmake = Generate(Rg40xxH(), {});
    EXPECT_TRUE(Contains(cmake, "set(CMAKE_CXX_FLAGS_RELEASE \"-DNDEBUG\")\n"));
    EXPECT_TRUE(Contains(cmake, "set(CMAKE_C_FLAGS_RELEASE \"-DNDEBUG\")\n"));
    EXPECT_TRUE(Contains(cmake, "\"$<$<COMPILE_LANGUAGE:CXX>:-O3>\""));
    EXPECT_EQ(Count(cmake, "-O3"), 1u);
    EXPECT_FALSE(Contains(cmake, "-O2"));
    // Directory-wide, before the engine is added, so the engine gets them too.
    EXPECT_LT(cmake.find("add_compile_options("), cmake.find("add_subdirectory(\"${DEKI_ENGINE_PATH}\""));
    EXPECT_FALSE(Contains(cmake, "target_compile_options(DekiGame"));
    EXPECT_TRUE(Contains(cmake, "target_link_options(DekiGame PRIVATE -s)"));
}

TEST_F(AnbernicBuildFilesTest, LoggingFollowsTheBuildOptions)
{
    BuildOptions quiet;
    quiet.enableLogging = false;
    EXPECT_FALSE(Contains(Generate(Rg40xxH(), {}, quiet), "DEKI_LOG_ENABLED"));

    BuildOptions verbose;
    verbose.enableLogging = true;
    verbose.enableInternalLogging = true;
    const std::string cmake = Generate(Rg40xxH(), {}, verbose);
    EXPECT_TRUE(Contains(cmake, "target_compile_definitions(deki-engine-core PUBLIC DEKI_LOG_ENABLED)"));
    EXPECT_TRUE(Contains(cmake, "target_compile_definitions(deki-engine-core PUBLIC DEKI_LOG_INTERNAL_ENABLED)"));
}

TEST_F(AnbernicBuildFilesTest, TheToolchainFileIsWrittenBesideIt)
{
    Generate(Rg40xxH(), {});
    const fs::path dir = AnbernicBuilder::BuildDirectoryFor(m_Dir.Path().string(), "anbernic_rg40xx_h");
    EXPECT_EQ(dir.filename().string(), "anbernic_rg40xx_h");
    EXPECT_TRUE(Contains(Read(dir / "toolchain.cmake"), "set(CMAKE_SYSTEM_NAME Linux)"));
}

TEST_F(AnbernicBuildFilesTest, AChangedToolchainFileStartsTheConfigureAfresh)
{
    // CMake reads a toolchain file only on the first configure.
    Generate(Rg40xxH(), {});
    const fs::path cache = AnbernicBuilder::BuildDirectoryFor(m_Dir.Path().string(), "anbernic_rg40xx_h") / "build";
    Write(cache / "CMakeCache.txt", "old");
    Generate(Rg40xxH(), {});
    EXPECT_TRUE(fs::exists(cache / "CMakeCache.txt")) << "unchanged settings keep the cache";

    PlatformConfig changed = Rg40xxH();
    changed.SetOption("cpuFlags", "-mcpu=cortex-a55");
    Generate(changed, {});
    EXPECT_FALSE(fs::exists(cache / "CMakeCache.txt"));
}

TEST_F(AnbernicBuildFilesTest, AMissingRequiredPackageFailsTheBuild)
{
    fs::remove_all(m_Dir.Path() / "packages" / "deki-anbernic-boards");
    EXPECT_FALSE(builder.GenerateBuildFiles(m_Dir.Path().string(), Rg40xxH(), {}));
}

TEST_F(AnbernicBuildFilesTest, TheProjectNameComesFromDekiJson)
{
    EXPECT_EQ(AnbernicBuilder::ProjectName(m_Dir.Path().string()), "My Game!");
}

// An older deki-desktop-integration, or any package with a main() of its own,
// stops the build before it compiles, naming the package: the game's entry is
// the engine's now, and two would only show as the linker's "multiple
// definition".
TEST_F(AnbernicBuildFilesTest, APackageWithItsOwnMainStopsTheBuildNamingIt)
{
    const fs::path pkg = m_Dir.Path() / "packages" / "deki-anbernic-boards";
    Write(pkg / "OldEntry.cpp", "int main(int argc, char* argv[])\n{\n    return 0;\n}\n");
    builder.SetBuildOptions({});
    std::string logged;
    Deki::LogSystem::SetLogCallback([&](Deki::LogLevel, const std::string& message, const char*, int)
                                    { logged += message + "\n"; });
    const bool generated = builder.GenerateBuildFiles(m_Dir.Path().string(), Rg40xxH(), { "DEKI_PACKAGE_ANBERNIC" });
    Deki::LogSystem::SetLogCallback(nullptr);
    EXPECT_FALSE(generated);
    EXPECT_TRUE(Contains(logged, "'deki-anbernic-boards' defines main() (OldEntry.cpp)")) << logged;
}

// A game built as a program shuts its packages down when it quits, freeing
// their memory (the render system, its passes, the 3D rasteriser's working
// memory), so the engine's leak check at shutdown finds nothing of theirs.
// The build leaves the engine's empty stub out, and its own init file
// defines the shutdown.
// The store offers the app only to devices with what its packages need, so a
// need left out offers it to devices without, say, Wi-Fi, and one put in by a
// package the build leaves out hides it from devices it would run on.
TEST_F(AnbernicBuildFilesTest, TheStoreNeedsAreThoseOfThePackagesTheBuildCompiles)
{
    auto addPackage = [&](const std::string& id, const std::string& define, const std::string& needs)
    {
        Write(m_Dir.Path() / "packages" / id / "package.json",
              "{\"id\":\"" + id + "\",\"buildDefine\":\"" + define +
                  "\",\"platformRequires\":[],\"requires\":[],\"deviceNeeds\":" + needs + "}");
    };
    // The platform's own package counts though no define names it.
    addPackage("deki-anbernic-boards", "DEKI_PACKAGE_ANBERNIC", R"(["wifi"])");
    addPackage("deki-ble", "DEKI_PACKAGE_BLE", R"(["bluetooth"])");
    addPackage("deki-gps", "DEKI_PACKAGE_GPS", R"(["gps"])");

    std::vector<std::string> needs;
    std::string error;
    ASSERT_TRUE(AnbernicBuilder::DeviceNeeds(m_Dir.Path().string(), Rg40xxH(), { "DEKI_PACKAGE_BLE" }, needs, error))
        << error;
    EXPECT_EQ(needs, (std::vector<std::string>{ "bluetooth", "wifi" }));

    addPackage("deki-ble", "DEKI_PACKAGE_BLE", R"(["Bluetooth"])");
    EXPECT_FALSE(AnbernicBuilder::DeviceNeeds(m_Dir.Path().string(), Rg40xxH(), { "DEKI_PACKAGE_BLE" }, needs, error));
    EXPECT_TRUE(Contains(error, "'deki-ble'")) << error;
}

TEST_F(AnbernicBuildFilesTest, TheGameShutsItsPackagesDownWhenItQuits)
{
    const std::string cmake = Generate(Rg40xxH(), { "DEKI_PACKAGE_ANBERNIC" });
    EXPECT_TRUE(Contains(cmake, "set(DEKI_GAME_DEFINES_PACKAGE_SYSTEMS ON)\nadd_subdirectory("));
    const std::string init =
        Read(AnbernicBuilder::BuildDirectoryFor(m_Dir.Path().string(), Rg40xxH().id) / "deki_package_init.gen.cpp");
    EXPECT_TRUE(Contains(init, "extern \"C\" void DekiInitPackageSystems(void)"));
    EXPECT_TRUE(Contains(init, "extern \"C\" void DekiShutdownPackageSystems(void)"));
}

// --- The stock firmware app ---

TEST(StockApp, TheFolderNameIsSafeOnTheCard)
{
    EXPECT_EQ(StockAppFolderName("gpu3d"), "gpu3d");
    EXPECT_EQ(StockAppFolderName("My Game!"), "My_Game");
    EXPECT_EQ(StockAppFolderName("../../Roms"), "Roms");
    EXPECT_EQ(StockAppFolderName("  "), "DekiGame");
    EXPECT_EQ(StockAppFolderName(""), "DekiGame");
    EXPECT_EQ(StockAppFolderName(std::string(80, 'a')).size(), 48u);
    // Imgs/ holds every app's picture, so an app may not be named after it.
    EXPECT_EQ(StockAppFolderName("Imgs"), "Imgs_Game");
    EXPECT_EQ(StockAppFolderName("imgs"), "imgs_Game");
}

TEST(StockApp, TheLaunchScriptRunsTheGameFromItsFolderWithLFEndings)
{
    const std::string script = StockAppLaunchScript("My Game\r\nrm -rf /", "My_Game");
    EXPECT_EQ(script.find('\r'), std::string::npos);
    EXPECT_EQ(script.rfind("#!/bin/sh\n", 0), 0u);
    // The line an install looks for before it replaces the script.
    EXPECT_TRUE(Contains(script, std::string("\n") + kStockAppScriptMark));
    // The script sits beside the folder, so it goes into it first.
    EXPECT_TRUE(Contains(script, "\ncd \"$(dirname \"$0\")/My_Game\" || exit 1\n"));
    EXPECT_TRUE(Contains(script, "\nchmod +x ./DekiGame 2>/dev/null\n"));
    EXPECT_TRUE(Contains(script, "\n./DekiGame > ./dekigame.out 2>&1\n"));
    // A card that does not let programs run from it: a copy in /tmp instead.
    EXPECT_TRUE(Contains(script, "\nif [ \"$code\" -eq 126 ]; then\n"));
    EXPECT_TRUE(Contains(script, "cp ./DekiGame /tmp/My_Game.DekiGame"));
    EXPECT_TRUE(Contains(script, "/tmp/My_Game.DekiGame > ./dekigame.out 2>&1\n"));
    // The label is only ever in a comment.
    EXPECT_FALSE(Contains(script, "\nrm -rf /"));
}

TEST(StockApp, TheShippedIconIsThere)
{
    EXPECT_TRUE(fs::is_regular_file(kPackage / "resources" / "apps" / "icon.png"));
}

TEST(StockApp, TheStartersSourceIsThere)
{
    // The builder compiles it with each game that shares the C library.
    const std::string source = Read(kPackage / "resources" / "launcher" / "DekiLauncher.cc");
    EXPECT_TRUE(Contains(source, "int main("));
    EXPECT_TRUE(Contains(source, "--library-path"));
}

namespace
{
// A built app as AnbernicBuilder packs it, in <dir>/APPS. The APPS folder.
fs::path MakeApp(const fs::path& dir, const std::string& folder,
                 const std::string& game = "\x7f"
                                           "ELF game")
{
    Write(dir / "src" / "DekiGame", game);
    Write(dir / "src" / "flash" / "project_data.bin", "settings");
    Write(dir / "src" / "flash" / "assets" / "a.bin", "asset");
    Write(dir / "src" / "icon.png", "png");
    StockAppSources sources;
    sources.executable = dir / "src" / "DekiGame";
    sources.payload = dir / "src" / "flash";
    sources.icon = dir / "src" / "icon.png";
    sources.label = folder;
    sources.folder = folder;
    std::string error;
    EXPECT_TRUE(AssembleStockApp(sources, dir / "APPS", error)) << error;
    return dir / "APPS";
}

// An Anbernic card as the stock firmware lays it out, with an app of its own
// in Roms/APPS that the editor did not install.
fs::path MakeCard(const fs::path& root)
{
    fs::create_directories(root / "Roms" / "GBA");
    Write(root / "Roms" / "APPS" / "Terminal.sh", "#!/bin/sh\n./Terminal/terminal\n");
    Write(root / "Roms" / "APPS" / "Terminal" / "terminal", "terminal");
    Write(root / "Roms" / "APPS" / "Imgs" / "Terminal.png", "terminal png");
    return root;
}
}  // namespace

TEST(StockApp, TheAppsFolderHasEverythingTheAppsListNeeds)
{
    TempDir dir;
    const fs::path apps = MakeApp(dir.Path(), "My_Game");
    EXPECT_TRUE(fs::is_regular_file(apps / "My_Game.sh"));
    EXPECT_TRUE(fs::is_regular_file(apps / "Imgs" / "My_Game.png"));
    for (const char* f : { "DekiGame", "flash/project_data.bin", "flash/assets/a.bin", ".deki-app" })
    {
        EXPECT_TRUE(fs::is_regular_file(apps / "My_Game" / f)) << f;
    }
    // The script starts the game; the folder holds nothing else.
    for (const char* f : { "launch.sh", "config.json", "icon.png" })
    {
        EXPECT_FALSE(fs::exists(apps / "My_Game" / f)) << f;
    }
    EXPECT_EQ(Read(apps / "My_Game.sh").find('\r'), std::string::npos);
    EXPECT_TRUE(Contains(Read(apps / "My_Game.sh"), kStockAppScriptMark));

    // Packing again leaves only the new app: APPS/ is the build's own.
    MakeApp(dir.Path(), "Renamed");
    EXPECT_FALSE(fs::exists(apps / "My_Game"));
    EXPECT_FALSE(fs::exists(apps / "My_Game.sh"));
    EXPECT_FALSE(fs::exists(apps / "Imgs" / "My_Game.png"));
    EXPECT_TRUE(fs::is_regular_file(apps / "Renamed.sh"));
}

TEST(StockApp, PackingWithoutAPayloadSaysSo)
{
    TempDir dir;
    Write(dir.Path() / "DekiGame", "x");
    Write(dir.Path() / "icon.png", "x");
    StockAppSources sources;
    sources.executable = dir.Path() / "DekiGame";
    sources.payload = dir.Path() / "flash";
    sources.icon = dir.Path() / "icon.png";
    sources.label = sources.folder = "G";
    std::string error;
    EXPECT_FALSE(AssembleStockApp(sources, dir.Path() / "APPS", error));
    EXPECT_TRUE(Contains(error, "boot payload")) << error;
}

// --- The app as the Deki store takes it ---

namespace
{
uint32_t Le16(const std::string& s, size_t at)
{
    return static_cast<uint8_t>(s[at]) | (static_cast<uint8_t>(s[at + 1]) << 8);
}

uint32_t Le32(const std::string& s, size_t at)
{
    return Le16(s, at) | (Le16(s, at + 2) << 16);
}

// A zip's files as its central directory lists them: name, Unix mode,
// method, CRC, and the bytes its local header points at.
struct ZipFile
{
    std::string name;
    uint32_t mode = 0;
    uint32_t method = 0;
    uint32_t crc = 0;
    std::string data;
};

// The CRC-32 zips keep (IEEE 802.3, reflected), a bit at a time: written
// apart from the packer's table-driven one, so it can check it.
uint32_t Crc32(const std::string& bytes)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char byte : bytes)
    {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
        {
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return ~crc;
}

std::vector<ZipFile> ReadZip(const std::string& zip)
{
    std::vector<ZipFile> files;
    const size_t end = zip.size() - 22;
    if (zip.size() < 22 || Le32(zip, end) != 0x06054b50)
    {
        return files;
    }
    size_t at = Le32(zip, end + 16);
    for (uint32_t n = 0; n < Le16(zip, end + 10); ++n)
    {
        EXPECT_EQ(Le32(zip, at), 0x02014b50u);
        ZipFile f;
        f.method = Le16(zip, at + 10);
        f.crc = Le32(zip, at + 16);
        const uint32_t size = Le32(zip, at + 24);
        const uint32_t nameLength = Le16(zip, at + 28);
        f.mode = Le32(zip, at + 38) >> 16;
        const uint32_t local = Le32(zip, at + 42);
        f.name = zip.substr(at + 46, nameLength);
        EXPECT_EQ(Le32(zip, local), 0x04034b50u);
        EXPECT_EQ(Le32(zip, local + 14), f.crc) << f.name << ": the local header's CRC is the central directory's";
        f.data = zip.substr(local + 30 + Le16(zip, local + 26) + Le16(zip, local + 28), size);
        files.push_back(f);
        at += 46 + nameLength + Le16(zip, at + 30) + Le16(zip, at + 32);
    }
    return files;
}

StoreAppDescription Described()
{
    StoreAppDescription d;
    d.id = "com.example.game";
    d.name = "My Game";
    d.version = "1.2.0";
    d.versionCode = 3;
    d.target = "anbernic-rg40xxh";
    d.needs = { "wifi" };
    d.screenWidth = 640;
    d.screenHeight = 480;
    return d;
}
}  // namespace

TEST(StoreZip, TheZipHoldsTheAppWithoutAScript)
{
    TempDir dir;
    const fs::path apps = MakeApp(dir.Path(), "My_Game");
    std::string error;
    const fs::path zip = dir.Path() / "store" / "My_Game.zip";
    ASSERT_TRUE(WriteStoreZip(apps / "My_Game", dir.Path() / "src" / "icon.png", Described(), zip, error)) << error;

    // Unzip tools refuse a file whose CRC is not its bytes'. The reference
    // first, against CRC-32's own check value.
    ASSERT_EQ(Crc32("123456789"), 0xCBF43926u);
    const auto files = ReadZip(Read(zip));
    std::vector<std::string> names;
    for (const auto& f : files)
    {
        names.push_back(f.name);
        EXPECT_EQ(f.method, 0u) << f.name << " is stored as it is";
        EXPECT_EQ(f.crc, Crc32(f.data)) << f.name;
    }
    ASSERT_EQ(names, (std::vector<std::string>{ "deki-app.json", "DekiGame", "icon.png", "flash/assets/a.bin",
                                                "flash/project_data.bin" }));
    EXPECT_EQ(files[1].data, "\x7f"
                             "ELF game");
    EXPECT_EQ(files[1].mode, 0100755u) << "the game stays executable";
    EXPECT_EQ(files[2].mode, 0100644u);
    EXPECT_EQ(files[2].data, "png");
    EXPECT_EQ(files[4].data, "settings");

    const auto json = nlohmann::json::parse(files[0].data);
    EXPECT_EQ(json["format"], 1);
    EXPECT_EQ(json["id"], "com.example.game");
    EXPECT_EQ(json["name"], "My Game");
    EXPECT_EQ(json["version"], "1.2.0");
    EXPECT_EQ(json["versionCode"], 3);
    EXPECT_EQ(json["target"], "anbernic-rg40xxh");
    EXPECT_EQ(json["system"]["name"], "anbernic");
    EXPECT_EQ(json["needs"], nlohmann::json::array({ "wifi" }));
    EXPECT_EQ(json["minScreen"], "640x480");

    // The same app makes the same zip.
    const fs::path again = dir.Path() / "again.zip";
    ASSERT_TRUE(WriteStoreZip(apps / "My_Game", dir.Path() / "src" / "icon.png", Described(), again, error));
    EXPECT_EQ(Read(zip), Read(again));
}

TEST(StockApp, AGameSharingTheCLibraryIsStartedFromRuntime)
{
    // DekiGame is then the static starter, and runtime/ holds the game with
    // the C library it was linked to.
    TempDir dir;
    Write(dir.Path() / "src" / "DekiGame", "the game");
    Write(dir.Path() / "src" / "starter", "the starter");
    Write(dir.Path() / "src" / "runtime" / "ld-linux-aarch64.so.1", "loader");
    Write(dir.Path() / "src" / "runtime" / "libc.so.6", "libc");
    Write(dir.Path() / "src" / "flash" / "project_data.bin", "settings");
    Write(dir.Path() / "src" / "icon.png", "png");
    StockAppSources sources;
    sources.executable = dir.Path() / "src" / "DekiGame";
    sources.launcher = dir.Path() / "src" / "starter";
    sources.runtime = dir.Path() / "src" / "runtime";
    sources.payload = dir.Path() / "src" / "flash";
    sources.icon = dir.Path() / "src" / "icon.png";
    sources.label = sources.folder = "My_Game";
    std::string error;
    ASSERT_TRUE(AssembleStockApp(sources, dir.Path() / "APPS", error)) << error;
    const fs::path app = dir.Path() / "APPS" / "My_Game";
    EXPECT_EQ(Read(app / "DekiGame"), "the starter");
    EXPECT_EQ(Read(app / "runtime" / "DekiGame"), "the game");
    EXPECT_EQ(Read(app / "runtime" / "ld-linux-aarch64.so.1"), "loader");
    EXPECT_EQ(Read(app / "runtime" / "libc.so.6"), "libc");
    EXPECT_TRUE(fs::is_regular_file(app / "flash" / "project_data.bin"));

    // The store's zip carries runtime/ too, the loader and the game runnable.
    const fs::path zip = dir.Path() / "My_Game.zip";
    ASSERT_TRUE(WriteStoreZip(app, sources.icon, Described(), zip, error)) << error;
    std::vector<std::string> runtime;
    for (const auto& f : ReadZip(Read(zip)))
    {
        if (f.name.rfind("runtime/", 0) == 0)
        {
            runtime.push_back(f.name);
            EXPECT_EQ(f.mode, 0100755u) << f.name;
        }
        if (f.name == "flash/project_data.bin")
        {
            EXPECT_EQ(f.mode, 0100644u);
        }
    }
    EXPECT_EQ(runtime, (std::vector<std::string>{ "runtime/DekiGame", "runtime/ld-linux-aarch64.so.1",
                                                  "runtime/libc.so.6" }));

    // A starter that was not packed stops the packing.
    sources.launcher = dir.Path() / "src" / "missing";
    EXPECT_FALSE(AssembleStockApp(sources, dir.Path() / "APPS", error));
}

TEST(StoreZip, AMissingGameSaysSo)
{
    TempDir dir;
    std::string error;
    EXPECT_FALSE(
        WriteStoreZip(dir.Path() / "nothing", dir.Path() / "icon.png", Described(), dir.Path() / "a.zip", error));
    EXPECT_TRUE(Contains(error, "DekiGame")) << error;
}

TEST(StoreZip, IdsVersionsAndNeedsAreTheStores)
{
    for (const char* id : { "com.example.game", "a.b", "io.github.someone.app", "x1.y_2.z-3" })
    {
        EXPECT_TRUE(IsStoreAppId(id)) << id;
    }
    for (const char* id : { "", "nodots", "Com.Example", "com..game", ".com.game", "com.game.", "com.-game",
                            "com.game_", "com.ga me", "com.game\n" })
    {
        EXPECT_FALSE(IsStoreAppId(id)) << id;
    }
    EXPECT_FALSE(IsStoreAppId("a." + std::string(63, 'b')));
    EXPECT_TRUE(IsStoreAppVersion("1.2.0+build-3"));
    for (const char* version : { "", "-1", "1.0 beta", "<1>" })
    {
        EXPECT_FALSE(IsStoreAppVersion(version)) << version;
    }
    EXPECT_FALSE(IsStoreAppVersion(std::string(33, '1')));
    EXPECT_TRUE(IsStoreNeedName("external-storage"));
    for (const char* need : { "", "GPS", "gps_l1", "wi fi" })
    {
        EXPECT_FALSE(IsStoreNeedName(need)) << need;
    }
}

// --- Finding cards, installing ---

TEST(AnbernicCards, OnlyACardWithRomsAppsCounts)
{
    TempDir dir;
    const fs::path first = MakeCard(dir.Path() / "first");
    const fs::path second = MakeCard(dir.Path() / "second");
    fs::create_directories(dir.Path() / "roms-only" / "Roms" / "GBA");
    fs::create_directories(dir.Path() / "apps-at-top" / "APPS");
    fs::create_directories(dir.Path() / "empty");
    Write(dir.Path() / "file" / "Roms" / "APPS", "not a folder");

    std::vector<std::string> roots;
    for (const char* name : { "roms-only", "second", "apps-at-top", "first", "empty", "file", "missing" })
    {
        roots.push_back((dir.Path() / name).string());
    }
    const std::vector<std::string> cards = AnbernicCardsAmong(roots);
    ASSERT_EQ(cards.size(), 2u);
    EXPECT_EQ(fs::path(cards[0]), second);
    EXPECT_EQ(fs::path(cards[1]), first);
}

TEST(AnbernicCards, AnInstallPutsTheAppInRomsAppsAndChecksIt)
{
    TempDir dir;
    const fs::path apps = MakeApp(dir.Path(), "My_Game");
    const fs::path card = MakeCard(dir.Path() / "card");
    const fs::path cardApps = card / "Roms" / "APPS";

    std::string error;
    std::vector<float> progress;
    ASSERT_TRUE(InstallStockApp(
        apps, card, "My_Game", nullptr, [&](float v, const std::string&) { progress.push_back(v); }, nullptr, error))
        << error;
    for (const char* f : { "DekiGame", "flash/project_data.bin", "flash/assets/a.bin", ".deki-app" })
    {
        EXPECT_EQ(Read(cardApps / "My_Game" / f), Read(apps / "My_Game" / f)) << f;
    }
    EXPECT_EQ(Read(cardApps / "My_Game.sh"), Read(apps / "My_Game.sh"));
    EXPECT_EQ(Read(cardApps / "Imgs" / "My_Game.png"), Read(apps / "Imgs" / "My_Game.png"));
    EXPECT_FALSE(progress.empty());
    EXPECT_FLOAT_EQ(progress.back(), 1.0f);

    // Nothing else on the card changed, and no staging folder or file is left:
    // Roms/APPS has Terminal, Terminal.sh, Imgs and the new app's two.
    EXPECT_EQ(Read(cardApps / "Terminal.sh"), "#!/bin/sh\n./Terminal/terminal\n");
    EXPECT_EQ(Read(cardApps / "Terminal" / "terminal"), "terminal");
    EXPECT_EQ(Read(cardApps / "Imgs" / "Terminal.png"), "terminal png");
    EXPECT_TRUE(fs::is_directory(card / "Roms" / "GBA"));
    EXPECT_EQ(EntriesIn(cardApps), 5u);
    EXPECT_EQ(EntriesIn(cardApps / "Imgs"), 2u);
}

// The check reads back what landed on the card. A file cut short (a full
// card) or changed (a failing one) between the copy and the check stops the
// install, says which, and leaves nothing behind: no app, no script.
TEST(AnbernicCards, AFileTheCardDidNotKeepStopsTheInstall)
{
    struct Case
    {
        const char* landed;
        const char* says;
    };
    for (const Case& c : { Case{ "\177EL", "did not copy whole" },  // the game is "\177ELF game"
                           Case{ "\177ELF gamf", "reads back different" } })
    {
        TempDir dir;
        const fs::path apps = MakeApp(dir.Path(), "My_Game");
        const fs::path card = MakeCard(dir.Path() / "card");
        const fs::path cardApps = card / "Roms" / "APPS";
        auto spoil = [&](float, const std::string& text)
        {
            if (text == "Checking DekiGame")
            {
                Write(cardApps / ".My_Game.deki-install" / "DekiGame", c.landed);
            }
        };
        std::string error;
        EXPECT_FALSE(InstallStockApp(apps, card, "My_Game", nullptr, spoil, nullptr, error));
        EXPECT_TRUE(Contains(error, "DekiGame") && Contains(error, c.says)) << error;
        EXPECT_FALSE(fs::exists(cardApps / "My_Game"));
        EXPECT_FALSE(fs::exists(cardApps / "My_Game.sh"));
        EXPECT_FALSE(fs::exists(cardApps / ".My_Game.deki-install"));
    }
}

TEST(AnbernicCards, ReinstallingReplacesTheEditorsOwnApp)
{
    TempDir dir;
    const fs::path card = MakeCard(dir.Path() / "card");
    const fs::path cardApps = card / "Roms" / "APPS";
    std::string error;
    ASSERT_TRUE(InstallStockApp(MakeApp(dir.Path() / "one", "G"), card, "G", nullptr, nullptr, nullptr, error));
    Write(cardApps / "G" / "flash" / "stale.bin", "left from before");

    ASSERT_TRUE(
        InstallStockApp(MakeApp(dir.Path() / "two", "G", "new game"), card, "G", nullptr, nullptr, nullptr, error))
        << error;
    EXPECT_EQ(Read(cardApps / "G" / "DekiGame"), "new game");
    EXPECT_FALSE(fs::exists(cardApps / "G" / "flash" / "stale.bin"));
    EXPECT_TRUE(Contains(Read(cardApps / "G.sh"), kStockAppScriptMark));
}

TEST(AnbernicCards, AnAppFolderTheEditorDidNotInstallIsLeftAlone)
{
    TempDir dir;
    const fs::path apps = MakeApp(dir.Path(), "Terminal");
    const fs::path card = MakeCard(dir.Path() / "card");
    const fs::path cardApps = card / "Roms" / "APPS";
    std::string error;
    EXPECT_FALSE(InstallStockApp(apps, card, "Terminal", nullptr, nullptr, nullptr, error));
    EXPECT_TRUE(Contains(error, "not installed by the Deki Editor")) << error;
    EXPECT_EQ(Read(cardApps / "Terminal" / "terminal"), "terminal");
    EXPECT_FALSE(fs::exists(cardApps / "Terminal" / "DekiGame"));
    EXPECT_EQ(Read(cardApps / "Terminal.sh"), "#!/bin/sh\n./Terminal/terminal\n");
    EXPECT_FALSE(fs::exists(cardApps / ".Terminal.deki-install"));
}

// A script of the same name with no folder beside it: still not the editor's.
TEST(AnbernicCards, AScriptTheEditorDidNotWriteIsLeftAlone)
{
    TempDir dir;
    const fs::path apps = MakeApp(dir.Path(), "Solo");
    const fs::path card = MakeCard(dir.Path() / "card");
    const fs::path cardApps = card / "Roms" / "APPS";
    Write(cardApps / "Solo.sh", "#!/bin/sh\necho solo\n");
    std::string error;
    EXPECT_FALSE(InstallStockApp(apps, card, "Solo", nullptr, nullptr, nullptr, error));
    EXPECT_TRUE(Contains(error, "not written by the Deki Editor")) << error;
    EXPECT_EQ(Read(cardApps / "Solo.sh"), "#!/bin/sh\necho solo\n");
    EXPECT_FALSE(fs::exists(cardApps / "Solo"));
    EXPECT_FALSE(fs::exists(cardApps / "Imgs" / "Solo.png"));
}

TEST(AnbernicCards, NothingIsWrittenToADriveThatIsNotAnAnbernicCard)
{
    TempDir dir;
    const fs::path apps = MakeApp(dir.Path(), "G");
    const fs::path notACard = dir.Path() / "usb";
    fs::create_directories(notACard / "APPS");
    fs::create_directories(notACard / "Roms");
    std::string error;
    EXPECT_FALSE(InstallStockApp(apps, notACard, "G", nullptr, nullptr, nullptr, error));
    EXPECT_TRUE(Contains(error, "not an Anbernic SD card")) << error;
    EXPECT_FALSE(fs::exists(notACard / "APPS" / "G"));
    EXPECT_FALSE(fs::exists(notACard / "Roms" / "APPS"));
}

TEST(AnbernicCards, ACancelledInstallLeavesTheOldAppAndNoStaging)
{
    TempDir dir;
    const fs::path card = MakeCard(dir.Path() / "card");
    const fs::path cardApps = card / "Roms" / "APPS";
    std::string error;
    ASSERT_TRUE(InstallStockApp(MakeApp(dir.Path() / "one", "G", "old"), card, "G", nullptr, nullptr, nullptr, error));
    std::atomic<bool> cancel{ true };
    EXPECT_FALSE(InstallStockApp(MakeApp(dir.Path() / "two", "G", "new"), card, "G", nullptr, nullptr, &cancel, error));
    EXPECT_EQ(Read(cardApps / "G" / "DekiGame"), "old");
    EXPECT_FALSE(fs::exists(cardApps / ".G.deki-install"));
}

// An install names its card as someone wrote it: the editor's tool, a script,
// the Build panel. The same drive with or without its separator is the card.
TEST(AnbernicCards, ACardIsTheSameWithOrWithoutATrailingSeparator)
{
#ifdef _WIN32
    EXPECT_TRUE(NamesAnbernicCard("E:", "E:"));
    EXPECT_TRUE(NamesAnbernicCard(R"(E:\)", "E:"));
    EXPECT_TRUE(NamesAnbernicCard("e:/", "E:"));
    EXPECT_FALSE(NamesAnbernicCard("F:", "E:"));
    EXPECT_FALSE(NamesAnbernicCard(R"(E:\Roms)", "E:"));
#else
    EXPECT_TRUE(NamesAnbernicCard("/media/user/SDCARD/", "/media/user/SDCARD"));
    EXPECT_FALSE(NamesAnbernicCard("/media/user/sdcard", "/media/user/SDCARD"));
    EXPECT_FALSE(NamesAnbernicCard("/media/user/SDCARD/Roms", "/media/user/SDCARD"));
#endif
    EXPECT_FALSE(NamesAnbernicCard("", "E:"));
}

// A rename gives the app a new folder and leaves the old one on the card,
// with the game's saves. The install names it, knowing it by the project id
// in its marker, and never names another project's app.
TEST(AnbernicCards, AnInstallFindsTheProjectsAppUnderAnEarlierName)
{
    TempDir dir;
    const fs::path card = MakeCard(dir.Path() / "card");
    const std::string mine = StockAppProjectId(dir.Path() / "project");
    const std::string other = StockAppProjectId(dir.Path() / "another");
    EXPECT_NE(mine, other);
    EXPECT_EQ(mine, StockAppProjectId(dir.Path() / "project" / ""));

    auto install = [&](const std::string& folder, const std::string& projectId)
    {
        const fs::path built = dir.Path() / ("build-" + folder);
        Write(built / "DekiGame", "x");
        Write(built / "flash" / "project_data.bin", "data");
        Write(built / "icon.png", "png");
        StockAppSources sources;
        sources.executable = built / "DekiGame";
        sources.payload = built / "flash";
        sources.icon = built / "icon.png";
        sources.label = sources.folder = folder;
        sources.projectId = projectId;
        std::string error;
        ASSERT_TRUE(AssembleStockApp(sources, built / "APPS", error)) << error;
        ASSERT_TRUE(InstallStockApp(built / "APPS", card, folder, nullptr, nullptr, nullptr, error)) << error;
    };
    install("gpu3d", mine);
    install("Other_Game", other);
    install("Unmarked", "");  // installed before the marker named its project
    install("3d-demo", mine);

    // Terminal, which the editor did not install, and Imgs are never named.
    EXPECT_EQ(EarlierAppsOfProject(card, mine, "3d-demo"), std::vector<std::string>{ "gpu3d" });
    EXPECT_TRUE(EarlierAppsOfProject(card, other, "Other_Game").empty());
    EXPECT_TRUE(EarlierAppsOfProject(card, "", "3d-demo").empty());
}
