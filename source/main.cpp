// JDRetro Wii U plugin, version 0.2
//
// Just Dance 2015 (Wii U) asks the console's account system for one login token (nn::act::AcquireIndependentServiceToken).
// Pretendo's account server does not know this game and refuses (error 102-2482), so the game never reaches Ubisoft's login.
// This plugin answers that one call itself, only inside Just Dance, and hands the game a plain token. The JDRetro server
// accepts any token. Everything else on the console (Pretendo, other games) is left alone.
#include <wups.h>
#include <coreinit/title.h>
#include <cstdint>
#include <cstring>

// Where the JDRetro server runs (the laptop). Change this if your laptop has a different address.
static const uint32_t SERVER_IP = (192u << 24) | (168u << 16) | (1u << 8) | 209u;
// The two built-in game-server addresses of Just Dance 2015 (UDP): 54.37.200.248 and 51.68.162.203.
static bool isGameServer(uint32_t ip) {
    return ip == ((54u << 24) | (37u << 16) | (200u << 8) | 248u) || ip == ((51u << 24) | (68u << 16) | (162u << 8) | 203u);
}
// Wii U socket addresses: byte 0 = length, byte 1 = family (2 = IPv4), bytes 2-3 = port, bytes 4-7 = address.
static bool redirectable(const void *sa, int len) {
    if (!sa || len < 8) return false;
    const uint8_t *b = (const uint8_t *) sa;
    if (b[1] != 2) return false;
    uint32_t ip = ((uint32_t) b[4] << 24) | ((uint32_t) b[5] << 16) | ((uint32_t) b[6] << 8) | b[7];
    return isGameServer(ip);
}
static void setIp(uint8_t *b, uint32_t ip) { b[4] = ip >> 24; b[5] = ip >> 16; b[6] = ip >> 8; b[7] = ip; }

WUPS_PLUGIN_NAME("JDRetro Wii U");
WUPS_PLUGIN_DESCRIPTION("Lets Just Dance 2015 (Wii U) log in to a private JDRetro server.");
WUPS_PLUGIN_VERSION("v0.2");
WUPS_PLUGIN_AUTHOR("JDRetro");
WUPS_PLUGIN_LICENSE("MIT");

// Title IDs of the Just Dance games this plugin applies to. 0005000010179100 = Just Dance 2015 (USA).
// Add the Europe and Japan IDs of the game here when you have them.
static bool isJustDance() {
    const uint64_t id = OSGetTitleID();
    return id == 0x0005000010179100ull;
}

DECL_FUNCTION(int, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, char *token, const char *clientId) {
    if (token && isJustDance()) {
        strcpy(token, "jdretro-wiiu-token");
        return 0; // success
    }
    return real_AcquireIndependentServiceToken__Q2_2nn3actFPcPCc(token, clientId);
}

// Send the game's two UDP game-server connections to the JDRetro server instead (only inside Just Dance).
DECL_FUNCTION(int, sendto, int fd, const void *buf, int len, int flags, const void *to, int tolen) {
    if (isJustDance() && redirectable(to, tolen) && tolen <= 32) {
        uint8_t copy[32];
        memcpy(copy, to, tolen);
        setIp(copy, SERVER_IP);
        return real_sendto(fd, buf, len, flags, copy, tolen);
    }
    return real_sendto(fd, buf, len, flags, to, tolen);
}

DECL_FUNCTION(int, connect, int fd, void *addr, int addrlen) {
    if (isJustDance() && redirectable(addr, addrlen) && addrlen <= 32) {
        uint8_t copy[32];
        memcpy(copy, addr, addrlen);
        setIp(copy, SERVER_IP);
        return real_connect(fd, copy, addrlen);
    }
    return real_connect(fd, addr, addrlen);
}

WUPS_MUST_REPLACE(sendto, WUPS_LOADER_LIBRARY_NSYSNET, sendto);
WUPS_MUST_REPLACE(connect, WUPS_LOADER_LIBRARY_NSYSNET, connect);
WUPS_MUST_REPLACE(AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, WUPS_LOADER_LIBRARY_NN_ACT, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc);
