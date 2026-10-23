#include "app/app.h"

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"Splinter Cell: Chaos Theory",      // window and splash
    .short_title = L"Chaos Theory",            // message boxes
    .name = L"ChaosTheory",                      // window classes, crash dumps, handover event
    .log = "chaostheory",                        // log file prefix
    .settings = "settings.toml",          // settings file beside the exe
    .splash = L"splash",                  // optional splash.png or splash.bmp beside the exe
    .missing = L"Put the game in the assets folder: its disc image (.iso), or sc3.xbe with its folders beside it.",
    // single player only: sc3.xbe is the program (chaostheory.nro). default.xbe (the boot logos and versus) is left out;
    // a mission start relaunches sc3.xbe into itself
    .images = {{"sc3.xbe", "chaostheory"}},
    .options = {},                        // game settings kept in the settings file
    .load = nullptr,                      // reads more from the settings file's toml::table
    .save = nullptr,                      // writes more into it
    .init = nullptr,                      // after the settings load, before the window and boot
    .loaded = nullptr,                    // image in memory, before its entry point runs
    .window = nullptr,                    // the game window is up
    .message = nullptr,                   // window messages first; true takes one
    .ui = nullptr,                        // ImGui drawing each frame
    .pad = nullptr,                       // changes a polled pad
    .rumble = nullptr,                    // changes a rumble before it is set
};
