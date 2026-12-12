#pragma once
// The in-game debug menu: the renderer's diagnostic switches flipped live on the console, one NRO for every A/B test.
// Hold - (BACK) and press d-pad down to open or close it; up and down choose, left and right (or A) change, B closes.
// The input side (FilterPad) runs on the threads polling the pads, the renderer reads the values once a frame
// (Generation, then Value) and draws the text (Rasterize) over the display picture.
#include <cstdint>

namespace input {
struct Pad;
}

namespace dbgmenu {

enum Item : int {
    kZcull,          // CT_ZCULL: 1 on, 0 off (the queue is made again)
    kRcpClamp,       // CT_RCP_CLAMP
    kDynRes,         // 0 dynamic, 1 fixed 1.0, 2 fixed 0.75 (CT_DYN_RES)
    kLightBarriers,  // CT_LIGHT_BARRIERS 0 full, 1 light, 2 force 3D feedback, 3 small color
    kFbDraw,         // CT_FB_DRAW: 1 feedback copies drawn by the 3D engine (default), 0 blitted by the 2D engine
    kGlowTaps,       // CT_GLOW_TAPS 0 (all) .. 8
    kGlowFast,       // CT_GLOW_FAST 0 (looped taps), 1 (written out), 2 (and shared between stages sampling one point)
    kAniso,          // CT_ANISO 1 .. 16
    kAlphaGuard,     // CT_ALPHA_GUARD
    kSkipAlphaOnly,  // draws writing alpha alone (colour write mask 0x01000000) skipped
    kSkipLit,        // lit passes blended DST_ALPHA, ONE skipped
    kSkipMultiply,   // multiply passes blended DST_COLOR, ZERO skipped
    kSkipGlow,       // the glow chain skipped: draws into its small square targets and draws sampling them
    kAlphaZero,      // alpha-only draws write their colour as 0 too
    kStampFix,       // the bound targets' render stamped again right before each draw (the haze fix), on by default
    kDrawBarrier,    // a full barrier before every draw (a brute-force sync test)
    kAutoDiag,       // the periodic trace and the shots file's dumps (as the env and the shots file ask)
    kDumpNow,        // action: every colour target and its alpha as TGA, this frame
    kTraceNow,       // action: the CT_RENDER_DIAG per-draw trace of one frame
    kRtCompress,     // CT_RT_COMPRESS, next launch (env.txt)
    kZeroCopy,       // CT_ZERO_COPY, next launch
    kSafeSched,      // CT_SAFE_SCHED, next launch
    kCount
};

// the renderer, once at its start: each item's value as the env set it
void SetDefaults(const int (&values)[kCount]);
// raised by each change, so the renderer looks only when it moved
uint32_t Generation();
int Value(int item);
bool Open();
// the actions asked for since the last call (bit per item: kDumpNow, kTraceNow)
uint32_t TakeActions();

// port 0's report as the game would see it: the combo opens and closes the menu, nothing reaches the game while open
void FilterPad(input::Pad& p);

struct Readout {
    double frame_ms, gpu_ms, scale;
    uint32_t draws;
};
// the menu as RGBA8 pixels, w x h (kWidth x kHeight), a translucent panel with the text
constexpr int kCols = 66, kRows = 28, kLine = 10;
constexpr int kWidth = kCols * 8 + 8, kHeight = kRows * kLine + 6;
void Rasterize(uint8_t* rgba, const Readout& r);

}  // namespace dbgmenu
