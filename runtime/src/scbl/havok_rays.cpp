// (scbl-nx) Havok's MOPP ray walks as host code (docs/havok-mopp-native.md): the walk is havok_rays.h, compared with
// the game's code by tools/scbl/check_havok_rays.py; here are the hooks and the way back into the game at a leaf.
// Built with -ffp-contract=off (CMakeLists.txt): a fused multiply-add rounds differently and takes other branches.
// SCBL_NATIVE_MOPP=0: the game's code (as havok_native.cpp).
#include <cstdlib>

#include "runtime.h"
#include "ab_test.h"
#include "cheats.h"
#include "havok_rays.h"

extern "C" void f_041B4548_orig(Cpu* c);
extern "C" void f_041B21C8_orig(Cpu* c);

namespace {

bool enabled() {
    static const bool v = [] {
        const char* e = getenv("SCBL_NATIVE_MOPP");
        return !e || *e != '0';
    }();
    return v && ab::g_native_rays.load(std::memory_order_relaxed);
}

constexpr uint32_t kRayInitFlag = 0x1241B8D4;  // the long ray's once-only initialisation (f_05014554 when zero)

// The game's function started at one node: a leaf has no children, so it reports the shape and returns. It reads the
// key offset from the query-float struct, which goes into a frame of its own on the guest stack.
template <bool Box>
struct GameLeaf {
    Cpu* c;
    uint32_t q, ray;
    void operator()(uint32_t node, uint32_t chunk, const havok_rays::Scale<Box>& s) {
        const uint32_t sp = c->r[1], frame = (sp - 0x60) & ~15u;
        st32(frame, sp);  // the back chain
        s.store(frame + 0x10);
        c->r[1] = frame;
        c->r[3] = q;
        c->r[4] = frame + 0x10;
        c->r[5] = node;
        c->r[6] = ray;  // (a leaf does not read it)
        c->r[7] = chunk;
        if (Box) f_041B21C8_orig(c);
        else f_041B4548_orig(c);
        c->r[1] = sp;
    }
};

template <bool Box>
void run(Cpu* c) {
    const uint32_t q = c->r[3], scale = c->r[4], node = c->r[5], ray = c->r[6], chunk = c->r[7];
    GameLeaf<Box> leaf{c, q, ray};
    havok_rays::Walk<Box, GameLeaf<Box>> walk{q, leaf};
    walk.run(scale, ray, node, chunk);
}

}  // namespace

// hkpMoppLongRayVirtualMachine::queryRayOnTree(const QueryInt*, const QueryFloat*, const uint8* code, ray*, int chunk)
extern "C" void hook_041B4548(Cpu* c) {
    if (!enabled() || !ld8(kRayInitFlag)) f_041B4548_orig(c);
    else run<false>(c);
}

// hkpMoppAabbCastVirtualMachine::queryRayOnTree, the same arguments
extern "C" void hook_041B21C8(Cpu* c) {
    cheats::tick(c);
    if (!enabled()) f_041B21C8_orig(c);
    else run<true>(c);
}
