// Relaunches on Horizon. The port is sc3.xbe alone (single player), as chaostheory.nro (app::kGame.images); the game
// starts each mission by relaunching sc3.xbe into itself with the mission in its launch data, so this NRO restarts
// itself, beside the one game/ and hdd/ in sdmc:/switch/chaostheory.
//
// The SDK's kernel::Relaunch has no Switch path, so build.sh links this in its place (-Wl,--wrap): the XAPI has
// already written the launch data page to hdd/launch.bin, which the next image's boot reads; the main thread's
// CleanExit then returns to the loader (hbloader) with the other NRO as the next program, and the NAME=value
// arguments passed on. The guest thread asking only requests it: the main thread is the one CleanExit cannot pause.
// kernel::Shutdown is wrapped the same way.
#include <arpa/inet.h>
#include <switch.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>

#include "core/log.h"

extern "C" int __system_argc;
extern "C" char** __system_argv;

namespace app {
void NX_NORETURN RequestCleanExit();  // clean_exit.cpp: the main thread exits, this one waits to be paused
}

extern "C" NX_NORETURN void __wrap__ZN6kernel8RelaunchEPKc(const char* exe) {
    std::string nro = std::string("sdmc:/switch/chaostheory/") + exe + ".nro";
    struct stat st {};
    if (!envHasNextLoad() || stat(nro.c_str(), &st) != 0) {
        LOGE("relaunch: cannot chain to %s (%s)", nro.c_str(), envHasNextLoad() ? "missing" : "no loader");
        logx::Flush();
        app::RequestCleanExit();
    }
    std::string argv = nro;
    for (int i = 1; i < __system_argc; i++)
        if (__system_argv[i] && std::strchr(__system_argv[i], '=')) argv += std::string(" ") + __system_argv[i];
    // the nxlink host, as nxlink gives it (libnx's nxlinkSetup reads the last argument): the next instance's log
    // streams to the same listener (nxlink -s has ended with this program: a listener of its own on port 28771)
    if (__nxlink_host.s_addr) {
        char host[24];
        std::snprintf(host, sizeof host, " %08x_NXLINK_", unsigned(__nxlink_host.s_addr));
        argv += host;
    }
    setenv("CT_NEXT_NRO", nro.c_str(), 1);
    setenv("CT_NEXT_ARGV", argv.c_str(), 1);
    LOGI("relaunch: into %s", nro.c_str());
    logx::Flush();
    app::RequestCleanExit();
}

// kernel::Shutdown, the title leaving for good (the dashboard, versus in default.xbe, which is not ported, or a
// shutdown): std::_Exit there runs on a guest thread, which leaves the main thread in the program the loader
// unmaps; the exit goes the same way as a relaunch instead, back to the Homebrew Menu
extern "C" NX_NORETURN void __wrap__ZN6kernel8ShutdownEi(int code) {
    LOGI("exit (%d): back to the loader", code);
    logx::Flush();
    unsetenv("CT_NEXT_NRO");
    unsetenv("CT_NEXT_ARGV");
    app::RequestCleanExit();
}
