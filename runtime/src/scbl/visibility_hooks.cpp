// (scbl-nx) The game's VisibilityPass::ProcessQueryResults (038FAACC): its occlusion queries (lights, geometry) are
// answered "visible" when their result is late (gx2/occlusion.cpp stale_answer); the lens flares' are not.
#include "runtime.h"

extern "C" void f_038FAACC_orig(Cpu* c);
namespace occlusion { int& light_queries_scope(); }  // gx2/occlusion.cpp

extern "C" void hook_038FAACC(Cpu* c) {
    occlusion::light_queries_scope()++;
    f_038FAACC_orig(c);
    occlusion::light_queries_scope()--;
}
