// The network, the online services, downloadable content and the GamePad's microphone, as on a console without a
// connection, without DLC and without a microphone. Blacklist plays its campaign offline; Spies vs. Mercs and the
// online features say they cannot connect.
#include <cstring>

#include "../runtime.h"

static constexpr uint32_t kOk = 0;
static constexpr uint32_t kFail = 0xA0000000;  // nn::Result: bit 31 set
static constexpr uint32_t kMinus1 = 0xFFFFFFFF;

// ---- nn_act (the account), offline
HLE(nn_act, IsNetworkAccount__Q2_2nn3actFv) { ret(c, 0); }
HLE(nn_act, IsSlotOccupied__Q2_2nn3actFUc) { ret(c, arg(c, 0) == 1); }
HLE(nn_act, GetAccountId__Q2_2nn3actFPc) { st8(arg(c, 0), 0); ret(c, kFail); }
HLE(nn_act, GetBirthday__Q2_2nn3actFPUsPUcT2) { st16(arg(c, 0), 1990); st8(arg(c, 1), 1); st8(arg(c, 2), 1); ret(c, kOk); }
HLE(nn_act, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc) { ret(c, kFail); }
HLE(nn_act, GetErrorCode__Q2_2nn3actFRCQ2_2nn6Result) { ret(c, 1100000); }
HLE(nn_acp, ACPIsOverAgeEx) { ret(c, 1); }

// ---- nn_ac (the connection): never connected
HLE(nn_ac, ConnectAsync__Q2_2nn2acFv) { ret(c, kFail); }
HLE(nn_ac, GetConnectResult__Q2_2nn2acFPQ2_2nn6Result) { st32(arg(c, 0), kFail); ret(c, kOk); }
HLE(nn_ac, GetConnectStatus__Q2_2nn2acFPQ3_2nn2ac6Status) { st32(arg(c, 0), 0); ret(c, kOk); }  // not connected
HLE(nn_ac, IsApplicationConnected__Q2_2nn2acFPb) { st8(arg(c, 0), 0); ret(c, kOk); }
HLE(nn_ac, GetAssignedAddress__Q2_2nn2acFPUl) { st32(arg(c, 0), 0); ret(c, kFail); }
HLE(nn_ac, GetAssignedSubnet__Q2_2nn2acFPUl) { st32(arg(c, 0), 0); ret(c, kFail); }
HLE(nn_ac, GetAssignedGateway__Q2_2nn2acFPUl) { st32(arg(c, 0), 0); ret(c, kFail); }
HLE(nn_ac, GetAssignedPreferedDns__Q2_2nn2acFPUl) { st32(arg(c, 0), 0); ret(c, kFail); }
HLE(nn_ac, GetAssignedAlternativeDns__Q2_2nn2acFPUl) { st32(arg(c, 0), 0); ret(c, kFail); }

// ---- nn_fp (friends): not logged in, no friends
HLE(nn_fp, Initialize__Q2_2nn2fpFv) { ret(c, kOk); }
HLE(nn_fp, Finalize__Q2_2nn2fpFv) { ret(c, kOk); }
HLE(nn_fp, SetNotificationHandler__Q2_2nn2fpFUiPFQ3_2nn2fp16NotificationTypeUiPv_vPv) { ret(c, kOk); }
HLE(nn_fp, IsOnline__Q2_2nn2fpFv) { ret(c, 0); }
HLE(nn_fp, HasLoggedIn__Q2_2nn2fpFv) { ret(c, 0); }
HLE(nn_fp, LoginAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv) { ret(c, kFail); }
HLE(nn_fp, GetMyPrincipalId__Q2_2nn2fpFv) { ret(c, 0); }
HLE(nn_fp, GetMyAccountId__Q2_2nn2fpFPc) { st8(arg(c, 0), 0); ret(c, kFail); }
HLE(nn_fp, GetMyPreference__Q2_2nn2fpFPQ3_2nn2fp10Preference) { ret(c, kFail); }
HLE(nn_fp, GetFriendList__Q2_2nn2fpFPUiT1UiT3) { if (arg(c, 1)) st32(arg(c, 1), 0); ret(c, kOk); }
HLE(nn_fp, GetBlackList__Q2_2nn2fpFPUiT1UiT3) { if (arg(c, 1)) st32(arg(c, 1), 0); ret(c, kOk); }
HLE(nn_fp, GetFriendAccountId__Q2_2nn2fpFPA17_cPCUiUi) { ret(c, kFail); }
HLE(nn_fp, GetFriendPresence__Q2_2nn2fpFPQ3_2nn2fp14FriendPresencePCUiUi) { ret(c, kFail); }
HLE(nn_fp, AddRecentPlayRecord__Q2_2nn2fpFPCQ3_2nn2fp16RecentPlayRecordUi) { ret(c, kOk); }
HLE(nn_fp, UpdateGameModeDescription__Q2_2nn2fpFPCw) { ret(c, kOk); }
HLE(nn_fp, ResultToErrorCode__Q2_2nn2fpFQ2_2nn6Result) { ret(c, 1210000); }

// ---- nn_aoc (downloadable content): none installed
HLE(nn_aoc, AOC_Initialize) { ret(c, 0); }
HLE(nn_aoc, AOC_Finalize) { ret(c, 0); }
HLE(nn_aoc, AOC_CalculateWorkBufferSize) { ret(c, 0x1000); }
HLE(nn_aoc, AOC_ListTitle) { if (arg(c, 0)) st32(arg(c, 0), 0); ret(c, 0); }  // (u32* count, titles, max, work, size)
HLE(nn_aoc, AOC_OpenTitle) { ret(c, kMinus1); }
HLE(nn_aoc, AOC_CloseTitle) { ret(c, 0); }
HLE(nn_aoc, AOC_GetPurchaseInfo) { ret(c, kMinus1); }

// ---- mic (the GamePad's microphone): none
HLE(mic, MICInit) { if (arg(c, 3)) st32(arg(c, 3), kMinus1); ret(c, kMinus1); }  // (instance, ringbuf, ..., int* error)
HLE(mic, MICUninit) { ret(c, kMinus1); }
HLE(mic, MICOpen) { ret(c, kMinus1); }
HLE(mic, MICClose) { ret(c, kMinus1); }
HLE(mic, MICGetState) { ret(c, kMinus1); }
HLE(mic, MICSetState) { ret(c, kMinus1); }
HLE(mic, MICGetStatus) { ret(c, kMinus1); }
HLE(mic, MICSetDataConsumed) { ret(c, kMinus1); }

// ---- nsysnet (sockets): the network is down. Byte order: the guest is big-endian, so these change nothing.
static constexpr uint32_t kENetDown = 50;
HLE(nsysnet, htonl) { ret(c, arg(c, 0)); }
HLE(nsysnet, ntohl) { ret(c, arg(c, 0)); }
HLE(nsysnet, htons) { ret(c, arg(c, 0) & 0xFFFF); }
HLE(nsysnet, ntohs) { ret(c, arg(c, 0) & 0xFFFF); }
HLE(nsysnet, socket) { ret(c, kMinus1); }
HLE(nsysnet, socketclose) { ret(c, 0); }
HLE(nsysnet, socketlasterr) { ret(c, kENetDown); }
HLE(nsysnet, bind) { ret(c, kMinus1); }
HLE(nsysnet, listen) { ret(c, kMinus1); }
HLE(nsysnet, accept) { ret(c, kMinus1); }
HLE(nsysnet, connect) { ret(c, kMinus1); }
HLE(nsysnet, shutdown) { ret(c, kMinus1); }
HLE(nsysnet, send) { ret(c, kMinus1); }
HLE(nsysnet, sendto) { ret(c, kMinus1); }
HLE(nsysnet, recv) { ret(c, kMinus1); }
HLE(nsysnet, recvfrom) { ret(c, kMinus1); }
HLE(nsysnet, select) { ret(c, kMinus1); }
HLE(nsysnet, setsockopt) { ret(c, kMinus1); }
HLE(nsysnet, getsockopt) { ret(c, kMinus1); }
HLE(nsysnet, getsockname) { ret(c, kMinus1); }
HLE(nsysnet, gethostbyname) { ret(c, 0); }
HLE(nsysnet, getaddrinfo) { if (arg(c, 3)) st32(arg(c, 3), 0); ret(c, 2); }  // EAI_AGAIN: no name server
HLE(nsysnet, freeaddrinfo) {}
HLE(nsysnet, gai_strerror) {
    static uint32_t text = 0;
    if (!text) { text = mem::runtime_alloc(32); mem::write_cstr(text, "network unavailable", 32); }
    ret(c, text);
}
HLE(nsysnet, inet_aton) { ret(c, 0); }
HLE(nsysnet, inet_pton) { ret(c, 0); }
HLE(nsysnet, inet_ntoa) {
    static uint32_t text = 0;
    if (!text) { text = mem::runtime_alloc(16); mem::write_cstr(text, "0.0.0.0", 16); }
    ret(c, text);
}
HLE(nsysnet, NSSLCreateContext) { ret(c, kMinus1); }
HLE(nsysnet, NSSLDestroyContext) { ret(c, 0); }

// ---- nlibcurl: no handles (curl_*_init return NULL), every operation fails
static constexpr uint32_t kCurleFailedInit = 2;
HLE(nlibcurl, curl_easy_init) { ret(c, 0); }
HLE(nlibcurl, curl_easy_cleanup) {}
HLE(nlibcurl, curl_easy_reset) {}
HLE(nlibcurl, curl_easy_setopt) { ret(c, kCurleFailedInit); }
HLE(nlibcurl, curl_easy_getinfo) { ret(c, kCurleFailedInit); }
HLE(nlibcurl, curl_multi_init) { ret(c, 0); }
HLE(nlibcurl, curl_multi_cleanup) { ret(c, 0); }
HLE(nlibcurl, curl_multi_add_handle) { ret(c, 1); }  // CURLM_BAD_HANDLE
HLE(nlibcurl, curl_multi_remove_handle) { ret(c, 1); }
HLE(nlibcurl, curl_multi_perform) { if (arg(c, 1)) st32(arg(c, 1), 0); ret(c, 1); }
HLE(nlibcurl, curl_multi_info_read) { if (arg(c, 1)) st32(arg(c, 1), 0); ret(c, 0); }
HLE(nlibcurl, curl_share_init) { ret(c, 0); }
HLE(nlibcurl, curl_share_cleanup) { ret(c, 0); }
HLE(nlibcurl, curl_share_setopt) { ret(c, 1); }
HLE(nlibcurl, curl_slist_append) { ret(c, 0); }
HLE(nlibcurl, curl_slist_free_all) {}
