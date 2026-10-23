// Hooks for sc3.xbe (single player and co-op), built into sc3.nro only (build.sh -i sc3 defines CT_IMAGE_SC3)
//
// None here yet: sc3.xbe's native replacements are in bink.cpp (the Bink library) and hot_*.cpp; the mission streamers'
// and the sound banks' fixes are file redirects in hooks.cpp, which both images share.
// Replace a recompiled function with X86_FUNC(sub_XXXXXXXX) { ... }, reach the original through
// __imp__sub_XXXXXXXX(ctx, base) (declared with X86_EXTERN_FUNC).
#ifdef CT_IMAGE_SC3
#include "cpu/x86_ops.h"
#include "kernel/kernel.h"

using namespace kernel;
#endif
