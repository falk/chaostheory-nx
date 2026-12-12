// The in-game debug menu (debug_menu.h): its items, the pad combo, env.txt for the switches read at start, the text.
#include "debug_menu.h"

#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "core/input.h"
#include "core/log.h"

namespace dbgmenu {

namespace {

// font8x8_basic (Daniel Hepper, github.com/dhepper/font8x8, public domain), ASCII 32 to 126, rows top down, bit 7 leftmost
constexpr uint8_t kFont[95][8] = {
#include "debug_font.inc"
};

struct Def {
    const char* name;
    const char* env;   // the env switch it mirrors, for env.txt (restart items) and the help line
    int lo, hi;
    bool restart;      // read once at start: written to env.txt, applies at the next launch
    bool action;       // A does it once
    const char* help;
};

constexpr Def kDefs[kCount] = {
    {"Zcull", "CT_ZCULL", 0, 1, false, false, "depth/stencil cull (queue rebuilt)"},
    {"RCP clamp", "CT_RCP_CLAMP", 0, 1, false, false, "VS 1/x clamped (VS recompiled)"},
    {"Render scale", "CT_DYN_RES", 0, 2, false, false, "dynamic, or fixed 1.0 / 0.75"},
    {"Light barriers", "CT_LIGHT_BARRIERS", 0, 3, false, false, "0 full, 1 light, 2 + 3D fb, 3 small color"},
    {"3D fb copy", "CT_FB_DRAW", 0, 1, false, false, "feedback copy: 3D draw, else 2D blit"},
    {"Glow taps", "CT_GLOW_TAPS", 0, 8, false, false, "0 = as many as cover it"},
    {"Glow shrink", "CT_GLOW_FAST", 0, 2, false, false, "0 loop, 1 unrolled, 2 + shared taps"},
    {"Anisotropy", "CT_ANISO", 1, 16, false, false, "forced on mipmapped textures"},
    {"Alpha guard", "CT_ALPHA_GUARD", 0, 1, false, false, "alpha-only draw blends RGB 0/1"},
    {"Skip alpha-only", nullptr, 0, 1, false, false, "draws with write mask A only"},
    {"Skip lit DA/ONE", nullptr, 0, 1, false, false, "blend DST_ALPHA, ONE (lights)"},
    {"Skip multiply", nullptr, 0, 1, false, false, "blend DST_COLOR, ZERO"},
    {"Skip glow chain", nullptr, 0, 1, false, false, "16-256 square targets + composite"},
    {"Alpha-only RGB 0", nullptr, 0, 1, false, false, "alpha-only draws write RGB 0"},
    {"Stamp fix", nullptr, 0, 1, false, false, "targets re-stamped before draw"},
    {"Barrier per draw", nullptr, 0, 1, false, false, "full barrier before every draw"},
    {"Auto trace/shots", "CT_RENDER_DIAG", 0, 1, false, false, "periodic trace + shots file"},
    {"Dump targets now", nullptr, 0, 0, false, true, "A: all targets + _a.tga, 1 frame"},
    {"Trace frame now", nullptr, 0, 0, false, true, "A: per-draw trace of 1 frame"},
    {"RT compress", "CT_RT_COMPRESS", 0, 1, true, false, "framebuffer compression"},
    {"Zero copy", "CT_ZERO_COPY", 0, 1, true, false, "GPU reads guest RAM in place"},
    {"Safe sched", "CT_SAFE_SCHED", 0, 1, true, false, "shader issue without UAM data"},
};

std::atomic<int> g_value[kCount];
int g_boot[kCount];  // the restart items' values at this launch
std::atomic<uint32_t> g_gen{0};
std::atomic<bool> g_open{false};
std::atomic<uint32_t> g_actions{0};
std::atomic<int> g_cursor{0};
std::atomic<bool> g_ready{false};
std::mutex g_lock;           // the pad filter's state, whichever thread polls
std::string g_status;        // the last change, under the panel
std::mutex g_status_lock;

std::string ValueText(int item, int v) {
    char b[32];
    switch (item) {
        case kDynRes: return v == 0 ? "dynamic" : v == 1 ? "fixed 1.00" : "fixed 0.75";
        case kLightBarriers: std::snprintf(b, sizeof(b), "%d", v); return b;
        case kGlowTaps: if (!v) return "all"; std::snprintf(b, sizeof(b), "%d", v); return b;
        case kGlowFast: return v == 0 ? "loop" : v == 1 ? "unrolled" : "shared";
        case kAniso: std::snprintf(b, sizeof(b), "%dx", v); return b;
        case kDumpNow: case kTraceNow: return "[A]";
        default: return v ? "on" : "off";
    }
}

void SetStatus(const std::string& s) {
    std::lock_guard lock(g_status_lock);
    g_status = s;
}

// env.txt with the line for name replaced (or dropped when value is null), its other lines kept as they were
bool WriteEnv(const char* name, const char* value) {
    const char* path = "sdmc:/switch/chaostheory/env.txt";
    std::vector<std::string> lines;
    if (FILE* f = std::fopen(path, "r")) {
        char line[512];
        while (std::fgets(line, sizeof(line), f)) {
            std::string l = line;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            size_t n = std::strlen(name);
            if (l.size() > n && l.compare(0, n, name) == 0 && l[n] == '=') continue;
            lines.push_back(l);
        }
        std::fclose(f);
    }
    if (value) lines.push_back(std::string(name) + "=" + value);
    std::string tmp = std::string(path) + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return false;
    for (const std::string& l : lines) std::fprintf(f, "%s\n", l.c_str());
    bool ok = std::fclose(f) == 0;
    if (ok) {
        std::remove(path);
        ok = std::rename(tmp.c_str(), path) == 0;
    }
    if (!ok) std::remove(tmp.c_str());
    return ok;
}

void Change(int item, int dir) {
    const Def& d = kDefs[item];
    if (d.action) {
        if (dir <= 0) return;  // A only
        g_actions.fetch_or(1u << item);
        LOGI("debug menu: %s", item == kDumpNow ? "dump render targets now" : "trace this frame");
        SetStatus(item == kDumpNow ? "dumping targets (shot_N_*.tga)" : "tracing one frame (log)");
        return;
    }
    int v = g_value[item].load();
    int n = v + (dir ? dir : 1);
    if (item == kAniso && dir) n = dir > 0 ? (v >= 16 ? 1 : v * 2 > 16 ? 16 : v < 1 ? 1 : v * 2) : (v <= 1 ? 16 : v / 2);
    if (n > d.hi) n = d.lo;
    if (n < d.lo) n = d.hi;
    g_value[item].store(n);
    g_gen.fetch_add(1);
    std::string text = ValueText(item, n);
    if (d.restart) {
        // the defaults (compression and zero copy on, safe scheduling off) leave env.txt without the line
        bool deflt = item == kSafeSched ? n == 0 : n == 1;
        bool ok = WriteEnv(d.env, deflt ? nullptr : (n ? "1" : "0"));
        LOGI("debug menu: %s = %s (%s=%d %s env.txt, applies at the next launch)", d.name, text.c_str(), d.env, n,
             ok ? "in" : "NOT WRITTEN to");
        SetStatus(std::string(d.name) + " = " + text + (ok ? ": env.txt, next launch" : ": env.txt write FAILED"));
    } else {
        LOGI("debug menu: %s = %s", d.name, text.c_str());
        SetStatus(std::string(d.name) + " = " + text);
    }
}

// the pad filter's state
uint16_t g_prev = 0;
bool g_prev_a = false, g_prev_b = false;
bool g_holding = false;     // BACK down, held back from the game while the combo may come
uint64_t g_back_tick = 0;
bool g_tap = false;         // BACK released inside the window: given to the game now, at least one poll
uint64_t g_tap_until = 0;
bool g_latch = false;       // after the combo or a close: buttons kept from the game until all are up

constexpr uint16_t kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kBack = 0x20;
constexpr uint64_t kComboWindowNs = 400000000ull;  // BACK held this long without the combo goes to the game
constexpr uint64_t kTapNs = 150000000ull;

void Toggle() {
    bool open = !g_open.load();
    g_open.store(open);
    g_gen.fetch_add(1);
    LOGI("debug menu: %s", open ? "opened" : "closed");
}

}  // namespace

void SetDefaults(const int (&values)[kCount]) {
    for (int i = 0; i < kCount; i++) {
        g_value[i].store(values[i]);
        g_boot[i] = values[i];
    }
    g_ready.store(true);
}

uint32_t Generation() { return g_gen.load(std::memory_order_relaxed); }
int Value(int item) { return g_value[item].load(std::memory_order_relaxed); }
bool Open() { return g_open.load(std::memory_order_relaxed); }
uint32_t TakeActions() { return g_actions.load(std::memory_order_relaxed) ? g_actions.exchange(0) : 0; }

void FilterPad(input::Pad& p) {
    if (!g_ready.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g_lock);
    const uint64_t now = armTicksToNs(armGetSystemTick());
    const uint16_t b = p.buttons;
    const bool a = p.analog[0] != 0, bb = p.analog[1] != 0;
    const uint16_t pressed = b & ~g_prev;
    const bool a_edge = a && !g_prev_a, b_edge = bb && !g_prev_b;
    g_prev = b, g_prev_a = a, g_prev_b = bb;
    bool any = b != 0;
    for (uint8_t v : p.analog) any |= v != 0;

    if (g_open.load()) {
        if ((b & kBack) && (pressed & kDown)) {
            Toggle();
            g_latch = true;
        } else if (b_edge) {
            Toggle();
            g_latch = true;
        } else if (!(b & kBack)) {
            int c = g_cursor.load();
            if (pressed & kUp) c = (c + kCount - 1) % kCount;
            if (pressed & kDown) c = (c + 1) % kCount;
            if (c != g_cursor.load()) g_cursor.store(c), g_gen.fetch_add(1);
            if (pressed & kLeft) Change(c, -1);
            if (pressed & kRight) Change(c, kDefs[c].action ? 0 : 1);
            if (a_edge) Change(c, 1);
        }
        // nothing reaches the game; the sticks rest
        input::Pad q;
        q.connected = p.connected;
        p = q;
        return;
    }
    if (g_latch) {
        if (!any) g_latch = false;
        else {
            p.buttons = 0;
            std::memset(p.analog, 0, sizeof(p.analog));
            return;
        }
    }
    if ((pressed & kBack) && !g_holding) g_holding = true, g_back_tick = now;
    if (g_holding) {
        if ((b & kBack) && (pressed & kDown || b & kDown)) {
            g_holding = false;
            Toggle();
            g_latch = true;
            p.buttons = 0;
            std::memset(p.analog, 0, sizeof(p.analog));
            return;
        }
        if (b & kBack) {
            if (now - g_back_tick < kComboWindowNs) p.buttons &= uint16_t(~kBack);
            else g_holding = false;  // a long press of BACK: the game's from here on
        } else {
            // a short tap: the game gets it now
            g_holding = false;
            g_tap = true;
            g_tap_until = now + kTapNs;
        }
    }
    if (g_tap) {
        p.buttons |= kBack;
        if (now >= g_tap_until) g_tap = false;
    }
}

void Rasterize(uint8_t* px, const Readout& r) {
    std::memset(px, 0, size_t(kWidth) * kHeight * 4);
    auto fill = [&](int x0, int y0, int w, int h, uint32_t rgba) {
        for (int y = y0; y < y0 + h && y < kHeight; y++)
            for (int x = x0; x < x0 + w && x < kWidth; x++) std::memcpy(px + (size_t(y) * kWidth + x) * 4, &rgba, 4);
    };
    auto text = [&](int col, int row, const char* s, uint32_t rgba) {
        int y0 = 3 + row * kLine + 1;
        for (int i = 0; s[i] && col + i < kCols; i++) {
            unsigned c = uint8_t(s[i]);
            if (c < 32 || c > 126) c = '?';
            const uint8_t* g = kFont[c - 32];
            int x0 = 4 + (col + i) * 8;
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++)
                    if (g[y] & (0x80 >> x)) std::memcpy(px + (size_t(y0 + y) * kWidth + x0 + x) * 4, &rgba, 4);
        }
    };
    // RGBA in memory order, as little endian words: 0xAABBGGRR
    constexpr uint32_t kPanel = 0xD8100804, kWhite = 0xFFFFFFFF, kGrey = 0xFFA0A0A0, kYellow = 0xFF40E0FF,
                       kBar = 0xFF804018, kGreen = 0xFF60FF60, kOrange = 0xFF40A0FF;
    fill(0, 0, kWidth, kHeight, kPanel);
    char line[kCols + 1];
    text(0, 0, "DEBUG MENU   -+down/B close  up/down  left/right/A", kYellow);
    std::snprintf(line, sizeof(line), "frame %6.2f ms  gpu %6.2f ms  draws %5u  scale %.3f", r.frame_ms, r.gpu_ms, r.draws, r.scale);
    text(0, 1, line, kGreen);
    const int cursor = g_cursor.load();
    for (int i = 0; i < kCount; i++) {
        const Def& d = kDefs[i];
        int row = 3 + i + (i >= kRtCompress ? 1 : 0);
        if (i == kRtCompress) text(0, row - 1, "-- next launch (writes env.txt) --", kGrey);
        if (i == cursor) fill(0, 3 + row * kLine, kWidth, kLine, kBar);
        int v = g_value[i].load();
        std::string val = ValueText(i, v);
        if (d.restart && v != g_boot[i]) val += "*";
        std::snprintf(line, sizeof(line), "%c%-17s %-11s %s", i == cursor ? '>' : ' ', d.name, val.c_str(), d.help);
        text(0, row, line, i == cursor ? kWhite : (d.restart && v != g_boot[i]) ? kOrange : kWhite);
    }
    {
        std::lock_guard lock(g_status_lock);
        if (!g_status.empty()) text(0, kRows - 2, g_status.c_str(), kYellow);
    }
    const Def& d = kDefs[cursor];
    if (d.env) {
        std::snprintf(line, sizeof(line), "env: %s%s", d.env, d.restart ? "  (* = changed, next launch)" : "");
        text(0, kRows - 1, line, kGrey);
    }
}

}  // namespace dbgmenu
