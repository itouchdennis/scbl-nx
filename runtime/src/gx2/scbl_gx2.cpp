// GX2 calls Blacklist makes that Wind Waker did not: rasterizer and depth state, surface queries, GX2R surfaces,
// the TV's scan mode, tessellation and stream-out switches, performance counters.
#include "gx2_cmd.h"
#include "gx2_regs.h"
#include "gx2_surface_calc.h"
#include "runtime.h"

using namespace Latte;
using gx2::set_reg;

uint32_t mem_default_alloc(uint32_t size, int32_t align);  // hle/coreinit_mem.cpp
void mem_default_free(uint32_t p);

static float fa(Cpu* c, int i) { return (float)c->f[1 + i].ps0; }  // i-th float argument

// ---------------------------------------------------------------- the TV
HLE(gx2, GX2GetSystemTVScanMode) { ret(c, 4); }      // GX2_TV_SCAN_MODE_720P
HLE(gx2, GX2GetSystemTVAspectRatio) { ret(c, 1); }   // 16:9
HLE(gx2, GX2SetTVGamma) {}

// ---------------------------------------------------------------- rasterizer and depth
// (rasterizer, zClip, halfZ): halfZ is the 0..1 depth range of Direct3D
HLE(gx2, GX2SetRasterizerClipControlEx) {
    LATTE_PA_CL_CLIP_CNTL r;
    bool raster = arg(c, 0) & 1, zclip = arg(c, 1) & 1, half_z = arg(c, 2) & 1;
    r.set_ZCLIP_NEAR_DISABLE(!zclip).set_ZCLIP_FAR_DISABLE(!zclip);
    r.set_DX_RASTERIZATION_KILL(!raster);
    r.set_DX_CLIP_SPACE_DEF(half_z);
    r.set_DX_LINEAR_ATTR_CLIP_ENA(true);
    set_reg(REGADDR::PA_CL_CLIP_CNTL, r.getRawValue());
}
// (frontOffset, frontScale, backOffset, backScale, clamp); the scales count 1/16 units
HLE(gx2, GX2SetPolygonOffset) {
    auto bits = [](float f) { uint32 u; memcpy(&u, &f, 4); return u; };
    set_reg(REGADDR::PA_SU_POLY_OFFSET_FRONT_SCALE, bits(fa(c, 1) * 16.0f));
    set_reg(REGADDR::PA_SU_POLY_OFFSET_FRONT_SCALE + 1, bits(fa(c, 0)));
    set_reg(REGADDR::PA_SU_POLY_OFFSET_FRONT_SCALE + 2, bits(fa(c, 3) * 16.0f));
    set_reg(REGADDR::PA_SU_POLY_OFFSET_FRONT_SCALE + 3, bits(fa(c, 2)));
    set_reg(REGADDR::PA_SU_POLY_OFFSET_CLAMP, bits(fa(c, 4)));
}
// (min, max) in pixels: 12.4 fixed point, min low, max high
HLE(gx2, GX2SetPointLimits) {
    uint32 lo = std::min<uint32>((uint32)(fa(c, 0) * 8.0f), 0xFFFF), hi = std::min<uint32>((uint32)(fa(c, 1) * 8.0f), 0xFFFF);
    set_reg(REGADDR::PA_SU_POINT_MINMAX, lo | (hi << 16));
}
HLE(gx2, GX2SetPrimitiveRestartIndex) { set_reg(REGADDR::VGT_MULTI_PRIM_IB_RESET_INDX, arg(c, 0)); }
// (depthTest, depthWrite, depthFunc): depth only, stencil off
HLE(gx2, GX2SetDepthOnlyControl) {
    LATTE_DB_DEPTH_CONTROL r;
    r.set_Z_ENABLE(arg(c, 0) != 0);
    r.set_Z_WRITE_ENABLE(arg(c, 1) != 0);
    r.set_Z_FUNC((E_COMPAREFUNC)(arg(c, 2) & 7));
    r.set_STENCIL_ENABLE(false);
    r.set_BACK_STENCIL_ENABLE(false);
    set_reg(REGADDR::DB_DEPTH_CONTROL, r.getRawValue());
}
// tessellation and stream-out: the renderers have neither; the draws run as plain ones
HLE(gx2, GX2SetTessellation) {}
HLE(gx2, GX2SetMinTessellationLevel) {}
HLE(gx2, GX2SetMaxTessellationLevel) {}
HLE(gx2, GX2SetStreamOutEnable) {
    static bool said = false;
    if (arg(c, 0) && !said) { said = true; LOG("[gx2] stream-out asked for; not supported"); }
}

// ---------------------------------------------------------------- surfaces
static GX2Surface* surface(uint32 a) { return (GX2Surface*)mem::ptr(a); }
// (as Cemu has them) the bits of one texel: a compressed format's block bits over its 4x4 texels
HLE(gx2, GX2GetSurfaceFormatBits) {
    E_GX2SURFFMT f = (E_GX2SURFFMT)arg(c, 0);
    uint32 bits = GetFormatBits(f);
    if (IsCompressedFormat(f)) bits /= 16;
    ret(c, bits);
}
HLE(gx2, GX2GetSurfaceMipPitch) {
    LatteAddrLib::AddrSurfaceInfo_OUT out{};
    gx2calc::CalculateSurfaceInfo(surface(arg(c, 0)), arg(c, 1), &out);
    ret(c, out.pitch);
}
// one slice of the level: AA samples x bytes per element x height x pitch. (Not the address library's sliceSize: for
// thick tiling that spans its four slices, and Blacklist filled its volume noise texture past the buffer's end.)
HLE(gx2, GX2GetSurfaceMipSliceSize) {
    GX2Surface* s = surface(arg(c, 0));
    LatteAddrLib::AddrSurfaceInfo_OUT out{};
    gx2calc::CalculateSurfaceInfo(s, arg(c, 1), &out);
    ret(c, (1u << (uint32)s->aa) * (out.bpp >> 3) * out.height * out.pitch);
}

// GX2R surfaces: the image and its mips in one block of the default heap. resFlag keeps the GX2R flags;
// bit 0x20000000 (ours) marks user memory, which GX2RDestroySurfaceEx leaves alone.
constexpr uint32 kUserMemory = 0x20000000;
HLE(gx2, GX2RCreateSurface) {
    uint32 a = arg(c, 0);
    GX2Surface* s = surface(a);
    s->resFlag = (uint32)arg(c, 1);
    gx2calc::CalcSurfaceSizeAndAlignment(s);
    uint32 image = s->imageSize, mips = s->mipSize, align = std::max<uint32>(s->alignment, 0x100);
    uint32 p = mem_default_alloc(((image + align - 1) & ~(align - 1)) + mips, (int32_t)align);
    if (!p) { ret(c, 0); return; }
    s->imagePtr = p;
    s->mipPtr = mips ? p + ((image + align - 1) & ~(align - 1)) : 0;
    ret(c, 1);
}
// (surface, flags, image, mips)
HLE(gx2, GX2RCreateSurfaceUserMemory) {
    GX2Surface* s = surface(arg(c, 0));
    s->resFlag = (uint32)arg(c, 3) | kUserMemory;
    gx2calc::CalcSurfaceSizeAndAlignment(s);
    s->imagePtr = arg(c, 1);
    s->mipPtr = arg(c, 2);
    ret(c, 1);
}
HLE(gx2, GX2RDestroySurfaceEx) {
    GX2Surface* s = surface(arg(c, 0));
    if (!((uint32)s->resFlag & kUserMemory) && (uint32)s->imagePtr) mem_default_free(s->imagePtr);
    s->imagePtr = 0;
    s->mipPtr = 0;
}
// (surface, mip, flags) -> the level's memory
HLE(gx2, GX2RLockSurfaceEx) {
    GX2Surface* s = surface(arg(c, 0));
    int32_t mip = (int32_t)arg(c, 1);
    ret(c, mip <= 0 ? (uint32)s->imagePtr : (uint32)s->mipPtr + (mip > 1 ? (uint32)s->mipOffset[mip - 1] : 0));
}
HLE(gx2, GX2RUnlockSurfaceEx) {}
HLE(gx2, GX2RInvalidateSurface) {}

// ---------------------------------------------------------------- performance counters: none
HLE(gx2, GX2PerfInit) {}
HLE(gx2, GX2PerfFree) {}
HLE(gx2, GX2PerfSetCollectionMethod) {}
HLE(gx2, GX2PerfTagEnableAll) {}
HLE(gx2, GX2PerfMetricsClear) {}
HLE(gx2, GX2PerfMetricEnable) { ret(c, 1); }
HLE(gx2, GX2PerfFrameStart) {}
HLE(gx2, GX2PerfFrameEnd) {}
HLE(gx2, GX2PerfGetNumPasses) { ret(c, 1); }
HLE(gx2, GX2PerfPassStart) {}
HLE(gx2, GX2PerfPassEnd) {}
HLE(gx2, GX2PerfTagStart) {}
HLE(gx2, GX2PerfTagEnd) {}
HLE(gx2, GX2PerfPrintTagResults) {}
