// coreinit and the system libraries' small functions Blacklist calls that Wind Waker did not.
#include <cstring>

#include "../runtime.h"

// ---- the C library's errno, per guest thread
static uint32_t errno_slot() {
    static thread_local uint32_t slot = 0;
    if (!slot) slot = mem::runtime_alloc(4);
    return slot;
}
HLE(coreinit, __gh_errno_ptr) { ret(c, errno_slot()); }
HLE(coreinit, __gh_get_errno) { ret(c, ld32(errno_slot())); }
HLE(coreinit, __gh_set_errno) { st32(errno_slot(), arg(c, 0)); }
HLE(coreinit, __ghs_flock_create) { st32(arg(c, 0), mem::runtime_alloc(8)); }
HLE(coreinit, __ghs_ftrylock_file) { ret(c, 0); }  // taken

// ---- system information
HLE(coreinit, OSInitSpinLock) { memset(mem::ptr(arg(c, 0)), 0, 0x10); }
HLE(coreinit, OSGetCoreCount) { ret(c, 3); }
HLE(coreinit, OSGetConsoleType) { ret(c, 0x03000050); }  // a retail console
HLE(coreinit, OSEnableForegroundExit) {}
HLE(coreinit, OSIsHomeButtonMenuEnabled) { ret(c, 1); }
HLE(coreinit, OSDynLoad_DelNotifyCallback) { ret(c, 0); }
// the address ranges the game reports at start (OSReportInfo); it maps no memory of its own
HLE(coreinit, OSGetMapVirtAddrRange) { st32(arg(c, 0), 0xA0000000); st32(arg(c, 1), 0x20000000); }
HLE(coreinit, OSGetDataPhysAddrRange) { st32(arg(c, 0), 0x50000000); st32(arg(c, 1), 0); }
HLE(coreinit, OSGetAvailPhysAddrRange) { st32(arg(c, 0), 0x50000000); st32(arg(c, 1), 0); }
HLE(coreinit, OSReportInfo) { LOG("[game] %s", mem::read_cstr(arg(c, 0)).c_str()); }

// ---- MCP (the system settings): one handle, the settings of a European console
HLE(coreinit, MCP_Open) { ret(c, 1); }
HLE(coreinit, MCP_Close) { ret(c, 0); }
HLE(coreinit, MCP_GetSysProdSettings) {
    // MCPSysProdSettings (layout not verified yet): +0x00 product area, +0x03 game region; bits 1 Japan, 2 USA, 4 Europe
    uint32_t out = arg(c, 1);
    memset(mem::ptr(out), 0, 0x46);
    st8(out + 0x03, 4);
    st32(out + 0x00, ld32(out) | 0x04000000);
    ret(c, 0);
}
HLE(coreinit, UCWriteSysConfig) { ret(c, 0); }
HLE(coreinit, UCDeleteSysConfig) { ret(c, 0); }

// ---- proc_ui: the game stays in the foreground
HLE(proc_ui, ProcUIInitEx) {}
HLE(proc_ui, ProcUISetMEM1Storage) {}
HLE(proc_ui, ProcUIRegisterCallbackCore) {}
HLE(proc_ui, ProcUIRegisterBackgroundCallback) {}
HLE(proc_ui, ProcUIClearCallbacks) {}

// ---- padscore: no Wii Remotes
HLE(padscore, KPADReset) {}
HLE(padscore, KPADSetBtnRepeat) {}
HLE(padscore, KPADSetConnectCallback) { ret(c, 0); }  // the previous callback
HLE(padscore, KPADShutdown) {}
HLE(padscore, WPADGetStatus) { ret(c, 3); }  // WPAD_STATE_SETUP done
HLE(padscore, WPADIsSpeakerEnabled) { ret(c, 0); }
HLE(padscore, WENCGetEncodeData) { ret(c, 0); }
HLE(vpad, VPADSetGyroZeroDriftMode) {}

// ---- nn_save
HLE(nn_save, SAVERollbackQuota) { ret(c, 0); }
