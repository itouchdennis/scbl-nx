// (scbl-nx) The game's own sound calls in the sound trace (WWHD_SOUND_TRACE=<file>, WWHD_SOUND_TRACE_SECONDS=<s>),
// beside the AX voice starts (hle/ax.cpp): how long after the game asks for a sound its voice starts. Some sounds
// (Sam's landing, doors) were heard ~200 ms late on the console while gunshots were on time, 2026-12-01.
#include "runtime.h"

namespace ax { void sound_trace_note(const char* what, uint32_t a, uint32_t b, uint32_t lr); }

extern "C" void f_0216750C_orig(Cpu* c);
extern "C" void f_02160A2C_orig(Cpu* c);
extern "C" void f_0215E604_orig(Cpu* c);
extern "C" void f_0215FFB0_orig(Cpu* c);
extern "C" void f_02164F54_orig(Cpu* c);
extern "C" void f_02167444_orig(Cpu* c);

// UDareAudioSubsystem::PlayLandSound(APawn*)
extern "C" void hook_0216750C(Cpu* c) {
    ax::sound_trace_note("PlayLandSound pawn/-", c->r[4], 0, c->lr);
    f_0216750C_orig(c);
}
// UDareAudioSubsystem::PlayAnimSound(AActor*, unsigned long id, ESoundModifier, const char*)
extern "C" void hook_02160A2C(Cpu* c) {
    ax::sound_trace_note("PlayAnimSound actor/id", c->r[4], c->r[5], c->lr);
    f_02160A2C_orig(c);
}
// UDareAudioSubsystem::PlaySound(AActor*, USound*, unsigned char, int, float, ESoundFadeType)
extern "C" void hook_0215E604(Cpu* c) {
    ax::sound_trace_note("PlaySound actor/sound", c->r[4], c->r[5], c->lr);
    f_0215E604_orig(c);
}
// UDareAudioSubsystem::PlaySurfaceSound(AActor*, ESurfaceSoundCategories, ESurfaceType, int, int)
extern "C" void hook_0215FFB0(Cpu* c) {
    ax::sound_trace_note("PlaySurfaceSound actor/category", c->r[4], c->r[5], c->lr);
    f_0215FFB0_orig(c);
}
// UDareAudioSubsystem::LoadSound(USound*)
extern "C" void hook_02164F54(Cpu* c) {
    ax::sound_trace_note("LoadSound sound/-", c->r[4], 0, c->lr);
    f_02164F54_orig(c);
}
// UDareAudioSubsystem::NotifySoundLoadingComplete(void*)
extern "C" void hook_02167444(Cpu* c) {
    ax::sound_trace_note("NotifySoundLoadingComplete arg/-", c->r[3], 0, c->lr);
    f_02167444_orig(c);
}
