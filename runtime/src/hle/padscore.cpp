// padscore (Wii Remotes, Pro Controllers): none connected. The host controller is the GamePad (system_stubs.cpp).
#include "../runtime.h"

namespace {
constexpr int32_t kWpadErrNoController = -1;
constexpr int32_t kKpadErrNoController = -1;
constexpr uint32_t kDevNone = 253;
}  // namespace

HLE(padscore, KPADInit) {}
HLE(padscore, KPADInitEx) {}
HLE(padscore, KPADGetMplsWorkSize) { ret(c, 0x5FE0); }
HLE(padscore, KPADSetMplsWorkarea) {}
HLE(padscore, WPADInit) {}
HLE(padscore, WPADEnableURCC) {}
HLE(padscore, WPADEnableWiiRemote) {}
HLE(padscore, WPADDisconnect) {}
HLE(padscore, WPADControlMotor) {}
HLE(padscore, WPADGetBatteryLevel) { ret(c, 0); }
HLE(padscore, WPADCanSendStreamData) { ret(c, 0); }
HLE(padscore, WPADSendStreamData) { ret(c, (uint32_t)kWpadErrNoController); }
HLE(padscore, WPADControlSpeaker) { ret(c, (uint32_t)kWpadErrNoController); }
HLE(padscore, WPADProbe) {
    if (uint32_t type = arg(c, 1)) st32(type, kDevNone);
    ret(c, (uint32_t)kWpadErrNoController);
}
HLE(padscore, KPADReadEx) {
    if (uint32_t err = arg(c, 3)) st32(err, (uint32_t)kKpadErrNoController);
    ret(c, 0);
}
HLE(padscore, KPADRead) { ret(c, 0); }
