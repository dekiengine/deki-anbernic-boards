#pragma once

// A Deki game as an app of Anbernic's stock firmware, and getting it onto the
// handheld's SD card.
//
// The stock menu's Apps list shows the shell scripts in Roms/APPS/ on the
// card and runs the one picked; folders there stay hidden. So a built game is
// a script and a folder beside it:
//
//   Roms/APPS/
//     <Folder>.sh        cd to <Folder>, run the game, its output to dekigame.out
//     <Folder>/
//       DekiGame         the game, a static AArch64 Linux executable; or,
//                        for a game linked to the shared C library, a
//                        static starter that runs runtime/DekiGame
//       runtime/         only then: the game and the C library it was
//                        linked to (the toolchain's), with its loader
//       flash/           the boot payload and assets (F:/ on the device)
//       .deki-app        says the editor made this folder, so it may replace it
//     Imgs/<Folder>.png  the Apps list's picture of it
//
// The names come from the project's. Installing replaces those three, and
// only when the editor made them: an app of the same name installed some
// other way is left alone, and the install says so.

#include <deki-editor/build/TargetBuilder.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace DekiEditor
{

/// The file that marks an app folder as the editor's.
inline constexpr const char* kStockAppMarker = ".deki-app";

/// The line every launch script the editor writes has, so an install knows
/// the script is its own to replace.
inline constexpr const char* kStockAppScriptMark = "# Made with Deki: the Deki Editor replaces this script";

/// A project name as an app name: letters, digits, '-' and '_' kept, anything
/// else made '_', at most 48 characters. "DekiGame" when nothing is left.
std::string StockAppFolderName(const std::string& projectName);

/// <Folder>.sh, with LF line endings (the handheld's shell reads a CR as part
/// of the command).
std::string StockAppLaunchScript(const std::string& label, const std::string& folder);

/// What an app is made from.
struct StockAppSources
{
    std::filesystem::path executable;  // the built DekiGame
    std::filesystem::path payload;     // the boot payload directory, which becomes flash/
    // For a game linked to the shared C library: the folder of that library,
    // which becomes runtime/ with the game in it, and the starter that
    // becomes DekiGame. Both empty for a static game.
    std::filesystem::path runtime;
    std::filesystem::path launcher;
    std::filesystem::path icon;        // the Apps list's picture
    std::string label;                 // the project's name
    std::string folder;                // StockAppFolderName of the project
    std::string projectId;             // StockAppProjectId of the project, kept in the marker
};

/// An id for the project at `projectPath`, the same for as long as its folder
/// stays where it is (a hash of the path, so the card does not carry the
/// computer's folder names). The app's marker holds it, so an install can
/// tell the project's app under an earlier name from another project's.
std::string StockAppProjectId(const std::filesystem::path& projectPath);

/// The app folders in the card's Roms/APPS, other than `folder`, that the
/// editor installed for the project `projectId`: its app under an earlier
/// name, which a rename leaves behind. Sorted.
std::vector<std::string> EarlierAppsOfProject(const std::filesystem::path& cardRoot, const std::string& projectId,
                                              const std::string& folder);

/// Makes <appsRoot>/<folder>.sh, <appsRoot>/<folder>/ and
/// <appsRoot>/Imgs/<folder>.png from `sources`. appsRoot is the build's own
/// APPS/ directory, emptied first so it holds this one app. False, with
/// `error` set, when something is missing or cannot be written.
bool AssembleStockApp(const StockAppSources& sources, const std::filesystem::path& appsRoot, std::string& error);

/// Whether `root` is an Anbernic stock firmware's SD card: Roms/APPS/ at the
/// top, where the stock menu finds its apps.
bool IsAnbernicCard(const std::filesystem::path& root);

/// The roots among `roots` that are Anbernic cards, in the order given.
std::vector<std::string> AnbernicCardsAmong(const std::vector<std::string>& roots);

/// Removable drives holding an Anbernic card, as deploy targets: the id is
/// the drive ("E:" on Windows, a mount point elsewhere), the label says what
/// it is.
std::vector<DeployTarget> FindAnbernicCards();

/// The directory an Anbernic card's deploy target id names ("E:" is "E:\").
std::filesystem::path AnbernicCardRoot(const std::string& deployTargetId);

/// Whether `given`, a deploy target as someone wrote it, names the card whose
/// id is `cardId`: the same drive or mount point, with or without a trailing
/// separator ("E:", "E:\" and "e:/" are one drive on Windows).
bool NamesAnbernicCard(const std::string& given, const std::string& cardId);

/// Copies the app in `appsDir` (the build's APPS/, as AssembleStockApp made
/// it) to <cardRoot>/Roms/APPS, replacing what is there when the editor made
/// it. The folder is copied into a temporary one beside it first and every
/// file checked against the original (size and SHA-256), so a card pulled out
/// halfway keeps the old app instead of half of the new one; the script and
/// the picture go last. `onProgress` gets 0..1. False, with `error` set, on
/// any problem.
bool InstallStockApp(const std::filesystem::path& appsDir, const std::filesystem::path& cardRoot,
                     const std::string& folder, const BuildOutputCallback& log,
                     const std::function<void(float, const std::string&)>& onProgress, const std::atomic<bool>* cancel,
                     std::string& error);

// ----------------------------------------------------------------------------
// The app as the Deki store takes it
//
// One zip, with no launch script (the store app on the handheld writes its
// own):
//
//   deki-app.json   what the store reads to know the app (below)
//   DekiGame        the game, or its starter
//   runtime/        with a starter: the game and its C library
//   icon.png        the Apps list's picture
//   flash/          the boot payload and assets
//
// The files are stored, not compressed: an app is a few MB, and the store app
// unpacks it with nothing but copying.
// ----------------------------------------------------------------------------

/// What deki-app.json says about an app.
struct StoreAppDescription
{
    std::string id;                  // the app id, as the store takes it (IsStoreAppId)
    std::string name;                // the project's name
    std::string version;             // the version people read (IsStoreAppVersion)
    int versionCode = 0;             // the version's number, higher for each new one
    std::string target;              // the store's name of the system, such as "anbernic-rg40xxh"
    std::vector<std::string> needs;  // what a device must have, from the packages built
    int screenWidth = 0;             // the smallest screen it is laid out for
    int screenHeight = 0;
};

/// Whether `id` is an app id the store takes: two or more parts joined by
/// dots, each of lowercase letters, digits, '-' and '_', starting and ending
/// with a letter or digit; 64 characters at most.
bool IsStoreAppId(const std::string& id);

/// Whether `version` is a version the store takes: a letter or digit, then up
/// to 31 letters, digits and . + -.
bool IsStoreAppVersion(const std::string& version);

/// Whether `need` names what a board has as the store's device list does:
/// lowercase letters, digits and '-', 32 at most.
bool IsStoreNeedName(const std::string& need);

/// deki-app.json for `description`.
std::string StoreAppDescriptionJson(const StoreAppDescription& description);

/// Writes the store's zip of the app folder `appDir` (as AssembleStockApp made
/// it; its marker is left out), with `icon` as icon.png and `description` as
/// deki-app.json. False, with `error` set, when a file cannot be read or the
/// zip cannot be written.
bool WriteStoreZip(const std::filesystem::path& appDir, const std::filesystem::path& icon,
                   const StoreAppDescription& description, const std::filesystem::path& zipPath, std::string& error);

}  // namespace DekiEditor
