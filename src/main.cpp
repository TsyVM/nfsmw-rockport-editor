// ─── NFSMW Map Editor — entry point ──────────────────────────────────────────
#include "core/Logger.h"
#include "core/AppConfig.h"
#include "core/KnownNames.h"
#include "ui/MainWindow.h"

#include <cstdio>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ctime>

// Crash safety: write a minidump beside the config file on any unhandled
// exception. dbghelp is loaded dynamically so the build needs no new link
// dependency; the autosave session marker survives the crash, which makes
// the next launch offer a restore.
static LONG WINAPI NfsmwCrashFilter(EXCEPTION_POINTERS* info) {
    using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int,
                                              void*, void*, void*);
    HMODULE dbghelp = LoadLibraryA("dbghelp.dll");
    if (dbghelp) {
        auto write = (MiniDumpWriteDumpFn)(void*)
            GetProcAddress(dbghelp, "MiniDumpWriteDump");
        if (write) {
            auto dir = nfsmw::AppConfig::ConfigPath().parent_path();
            char name[64];
            std::time_t now = std::time(nullptr);
            std::tm tmv{};
            localtime_s(&tmv, &now);
            std::strftime(name, sizeof(name), "crash_%Y%m%d_%H%M%S.dmp", &tmv);
            const auto path = dir / name;
            HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_WRITE, 0,
                                      nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                struct {
                    DWORD ThreadId;
                    EXCEPTION_POINTERS* ExceptionPointers;
                    BOOL ClientPointers;
                } mdei{ GetCurrentThreadId(), info, FALSE };
                write(GetCurrentProcess(), GetCurrentProcessId(), file,
                      /*MiniDumpNormal*/ 0, &mdei, nullptr, nullptr);
                CloseHandle(file);
            }
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(NfsmwCrashFilter);
#endif
    nfsmw::Logger::Init("mapeditor.log");
    LOG_INFO("NFSMW Map Editor starting");

    // Seed the hash→name resolver with retail-confirmed attribute/scenery/
    // pursuit names so hashes display as readable strings out of the box.
    size_t seeded = nfsmw::RegisterKnownNames();
    LOG_INFO("Registered {} known names", seeded);

    // Load erts_strings.json + reflection_classes.json from assets/data/
    // (placed next to the executable by the CMake post-build copy step).
    const auto assetsData = nfsmw::AppConfig::ConfigPath().parent_path() / "assets" / "data";
    size_t vaultSeeded = nfsmw::RegisterVaultNames(assetsData);
    LOG_INFO("Registered {} vault names from reference data", vaultSeeded);

    nfsmw::MainWindow window;
    if (auto r = window.Init(1600, 900); !r) {
        LOG_CRITICAL("Init failed: {}", r.error);
        std::fprintf(stderr, "Init failed: %s\n", r.error.c_str());
        return 1;
    }

    // Optional CLI arg: a Most Wanted install directory to open on startup.
    if (argc > 1)
        window.OpenGameDir(argv[1]);

    window.Run();

    LOG_INFO("NFSMW Map Editor exiting");
    nfsmw::Logger::Shutdown();
    return 0;
}
