// What an Anbernic app starts: DekiGame in the app's folder.
//
// The game itself is runtime/DekiGame. It is linked against the C library in
// runtime/ (the toolchain's, newer than any firmware's) rather than built
// static, so it can load the GPU's driver, which needs a shared C library.
// This program is static, so it runs whatever C library the firmware has, and
// starts the game through the loader of the library beside it.
//
// The Deki Editor's Anbernic builder compiles it with the game. It uses only
// the C library, so it stays small. It is a .cc file because a game's build
// compiles every .cpp and .c in a package, and this main() would be its
// second.

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace
{

constexpr const char* kLoader = "ld-linux-aarch64.so.1";
constexpr const char* kGame = "DekiGame";
// Where runtime/ is copied when the card does not let programs run from it.
constexpr const char* kTmpRuntime = "/tmp/deki-runtime";

bool IsFile(const char* path)
{
    struct stat st{};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool Join(char* out, size_t size, const char* dir, const char* name)
{
    const int n = std::snprintf(out, size, "%s/%s", dir, name);
    return n > 0 && static_cast<size_t>(n) < size;
}

// The folder holding the game's runtime/: beside this program, or in the
// current folder (the launch script runs a copy of this program from /tmp
// when the card does not let programs run, and stays in the app's folder).
bool FindRuntime(char* runtime, size_t size)
{
    char self[PATH_MAX];
    const ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (length > 0)
    {
        self[length] = '\0';
        if (char* slash = std::strrchr(self, '/'))
        {
            *slash = '\0';
            char loader[PATH_MAX];
            if (Join(runtime, size, self, "runtime") && Join(loader, sizeof(loader), runtime, kLoader) &&
                IsFile(loader))
            {
                return true;
            }
        }
    }
    char here[PATH_MAX];
    char loader[PATH_MAX];
    return getcwd(here, sizeof(here)) && Join(runtime, size, here, "runtime") &&
           Join(loader, sizeof(loader), runtime, kLoader) && IsFile(loader);
}

// Copies every file in `from` into `to`, executable.
bool CopyFiles(const char* from, const char* to)
{
    mkdir(to, 0755);
    DIR* dir = opendir(from);
    if (!dir)
    {
        return false;
    }
    bool ok = true;
    while (dirent* entry = readdir(dir))
    {
        char source[PATH_MAX];
        char target[PATH_MAX];
        if (entry->d_name[0] == '.' || !Join(source, sizeof(source), from, entry->d_name) ||
            !Join(target, sizeof(target), to, entry->d_name) || !IsFile(source))
        {
            continue;
        }
        const int in = open(source, O_RDONLY);
        const int out = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        char buffer[65536];
        ssize_t got = 0;
        while (in >= 0 && out >= 0 && (got = read(in, buffer, sizeof(buffer))) > 0)
        {
            ok = ok && write(out, buffer, static_cast<size_t>(got)) == got;
        }
        ok = ok && in >= 0 && out >= 0 && got == 0;
        if (in >= 0)
        {
            close(in);
        }
        if (out >= 0)
        {
            close(out);
        }
    }
    closedir(dir);
    return ok;
}

// Runs the game in `runtime` through its loader; returns only when it could not.
void Start(const char* runtime, int argc, char** argv)
{
    char loader[PATH_MAX];
    char game[PATH_MAX];
    if (!Join(loader, sizeof(loader), runtime, kLoader) || !Join(game, sizeof(game), runtime, kGame))
    {
        return;
    }
    // An unpacker that keeps no modes (the store's zip, a copy from a
    // computer) leaves the loader without its execute bit.
    if (access(loader, X_OK) != 0)
    {
        chmod(loader, 0755);
    }

    // loader --argv0 <name> --library-path <runtime> <game> <the game's arguments>
    constexpr int kOwn = 6;
    char* args[kOwn + 64 + 1];
    int n = 0;
    args[n++] = loader;
    args[n++] = const_cast<char*>("--argv0");
    args[n++] = argv[0];
    args[n++] = const_cast<char*>("--library-path");
    args[n++] = const_cast<char*>(runtime);
    args[n++] = game;
    for (int i = 1; i < argc && n < kOwn + 64; ++i)
    {
        args[n++] = argv[i];
    }
    args[n] = nullptr;
    execv(loader, args);
}

}  // namespace

int main(int argc, char** argv)
{
    char runtime[PATH_MAX];
    if (!FindRuntime(runtime, sizeof(runtime)))
    {
        std::fprintf(stderr, "DekiLauncher: runtime/%s is missing beside DekiGame; install the game again\n", kLoader);
        return 127;
    }
    Start(runtime, argc, argv);
    const int why = errno;

    // A card mounted without the right to run programs: from memory instead.
    if ((why == EACCES || why == EPERM) && CopyFiles(runtime, kTmpRuntime))
    {
        Start(kTmpRuntime, argc, argv);
    }
    std::fprintf(stderr, "DekiLauncher: cannot start %s/%s: %s\n", runtime, kGame, std::strerror(errno));
    return 126;
}
