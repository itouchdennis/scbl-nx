// padscore (Wii Remotes, Pro Controllers): in Pro Controller mode (pad::pro_controller) channel 0 is a Wii U Pro
// Controller fed by the host's controller and keyboard; nothing else is connected.
#include <cstring>

#include "../runtime.h"
#include "../scbl/pad.h"

namespace {
constexpr int32_t kWpadErrNone = 0, kWpadErrNoController = -1;
constexpr int32_t kKpadErrNone = 0, kKpadErrNoController = -2;
constexpr uint8_t kDevURCC = 31, kDevNone = 253, kFormatURCC = 22;

bool connected(uint32_t chan) { return chan == 0 && pad::pro_controller(); }

// VPAD button bits -> Pro Controller (URCC) bits
uint32_t pro_buttons(uint32_t v) {
    static const uint32_t map[][2] = {
        {pad::kUp, 0x1},     {pad::kLeft, 0x2},    {pad::kZR, 0x4},     {pad::kX, 0x8},
        {pad::kA, 0x10},     {pad::kY, 0x20},      {pad::kB, 0x40},     {pad::kZL, 0x80},
        {pad::kR, 0x200},    {pad::kPlus, 0x400},  {pad::kHome, 0x800}, {pad::kMinus, 0x1000},
        {pad::kL, 0x2000},   {pad::kDown, 0x4000}, {pad::kRight, 0x8000},
        {pad::kStickR, 0x10000}, {pad::kStickL, 0x20000},
    };
    uint32_t out = 0;
    for (auto& m : map)
        if (v & m[0]) out |= m[1];
    return out;
}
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
HLE(padscore, WPADGetBatteryLevel) { ret(c, 4); }  // full
HLE(padscore, WPADCanSendStreamData) { ret(c, 0); }
HLE(padscore, WPADSendStreamData) { ret(c, (uint32_t)kWpadErrNoController); }
HLE(padscore, WPADControlSpeaker) { ret(c, (uint32_t)kWpadErrNoController); }
HLE(padscore, WPADProbe) {  // (chan, uint32* type) -> WPAD error
    bool on = connected(arg(c, 0));
    if (uint32_t type = arg(c, 1)) st32(type, on ? kDevURCC : kDevNone);
    ret(c, (uint32_t)(on ? kWpadErrNone : kWpadErrNoController));
}
// KPADReadEx(chan, KPADStatus* buf, count, int32* err) -> samples written
HLE(padscore, KPADReadEx) {
    uint32_t chan = arg(c, 0), st = arg(c, 1), count = arg(c, 2), err = arg(c, 3);
    if (!connected(chan) || !st || (int32_t)count <= 0) {
        if (err) st32(err, (uint32_t)(connected(chan) ? kKpadErrNone : kKpadErrNoController));
        ret(c, 0);
        return;
    }
    static uint32_t last = 0;
    pad::State p = pad::read();
    uint32_t hold = pro_buttons(p.buttons);
    memset(mem::ptr(st), 0, 0xF0);
    st8(st + 0x5C, kDevURCC);     // device type
    st8(st + 0x5D, 0);            // WPAD error
    st8(st + 0x5F, kFormatURCC);  // data format
    st32(st + 0x60, hold);        // the Pro Controller's buttons: hold, trigger, release
    st32(st + 0x64, hold & ~last);
    st32(st + 0x68, last & ~hold);
    last = hold;
    stf32(st + 0x6C, p.lx); stf32(st + 0x70, p.ly);  // left stick
    stf32(st + 0x74, p.rx); stf32(st + 0x78, p.ry);  // right stick
    st32(st + 0x7C, 1);  // charging
    st32(st + 0x80, 1);  // cable
    if (err) st32(err, kKpadErrNone);
    ret(c, 1);
}
HLE(padscore, KPADRead) { ret(c, 0); }
