// JDRetro Wii U plugin, version 0.5
//
// 1) Just Dance 2015 (Wii U) asks the console's account system for one login token (nn::act::AcquireIndependentServiceToken).
//    Pretendo's account server does not know this game and refuses (error 102-2482). This plugin answers that one call itself,
//    only inside Just Dance, and hands the game a plain token. The JDRetro server accepts any token.
// 2) Diagnostics, only inside Just Dance: it reports where the game sends UDP packets (the game-server connection is UDP) and the
//    game's own console messages to the laptop (UDP port 4405). It never touches the game's web (TCP) connections.
//    Version 0.5 no longer hooks connect() and send(): in the last test the game's web connections never reached the laptop while
//    those hooks were active, so they were taken out.
#include <wups.h>
#include <coreinit/title.h>
#include <cstdint>
#include <cstring>
#include <cstdio>

WUPS_PLUGIN_NAME("JDRetro Wii U");
WUPS_PLUGIN_DESCRIPTION("Lets Just Dance 2015 (Wii U) log in to a private JDRetro server.");
WUPS_PLUGIN_VERSION("v0.5");
WUPS_PLUGIN_AUTHOR("JDRetro");
WUPS_PLUGIN_LICENSE("MIT");

static bool isJustDance() {
    const uint64_t id = OSGetTitleID();
    return id == 0x0005000010179100ull;
}

// Address of the laptop that receives the diagnostics (192.168.1.209), UDP port 4405.
static const uint8_t LOG_ADDR[16] = {16, 2, 0x11, 0x35, 192, 168, 1, 209, 0, 0, 0, 0, 0, 0, 0, 0};
static int g_logfd = -1;
static volatile int g_inLog = 0;

static void rawLog(const char *text, bool mayCreateSocket);

// Only needed so the plugin can open its own small UDP socket for the diagnostics. It changes nothing.
DECL_FUNCTION(int, socket, int family, int type, int proto) {
    return real_socket(family, type, proto);
}

// The game's UDP packets: the destination is reported BEFORE the packet is sent, then the packet is sent unchanged.
DECL_FUNCTION(int, sendto, int fd, const void *buf, int len, int flags, const void *to, int tolen) {
    if (!g_inLog && to && tolen >= 8 && isJustDance()) {
        const uint8_t *b = (const uint8_t *) to;
        const int port = (b[2] << 8) | b[3];
        if (port != 4405) { // 4405 is the console's own log channel
            char line[112];
            char hex[28] = "";
            const uint8_t *p = (const uint8_t *) buf;
            for (int i = 0; p && i < 8 && i < len; i++) snprintf(hex + i * 3, 4, "%02x ", p[i]);
            snprintf(line, sizeof(line), "[JDR] sendto fd=%d %d.%d.%d.%d:%d %d bytes: %s", fd, b[4], b[5], b[6], b[7], port, len, hex);
            rawLog(line, true);
        }
    }
    return real_sendto(fd, buf, len, flags, to, tolen);
}

static void rawLog(const char *text, bool mayCreateSocket) {
    if (g_inLog) return;
    g_inLog = 1;
    if (g_logfd < 0 && mayCreateSocket) g_logfd = real_socket(2, 2, 0);
    if (g_logfd >= 0) real_sendto(g_logfd, text, (int) strlen(text), 0, LOG_ADDR, 16);
    g_inLog = 0;
}

// The game's own console messages (if it prints any).
DECL_FUNCTION(void, OSConsoleWrite, const char *msg, uint32_t size) {
    if (isJustDance() && msg && size > 0 && size < 90) {
        char tmp[100];
        char line[120];
        memcpy(tmp, msg, size);
        tmp[size] = 0;
        snprintf(line, sizeof(line), "[JDR] game: %s", tmp);
        rawLog(line, false);
    }
    real_OSConsoleWrite(msg, size);
}

DECL_FUNCTION(int, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, char *token, const char *clientId) {
    if (token && isJustDance()) {
        strcpy(token, "jdretro-wiiu-token");
        return 0;
    }
    return real_AcquireIndependentServiceToken__Q2_2nn3actFPcPCc(token, clientId);
}

WUPS_MUST_REPLACE(socket, WUPS_LOADER_LIBRARY_NSYSNET, socket);
WUPS_MUST_REPLACE(sendto, WUPS_LOADER_LIBRARY_NSYSNET, sendto);
WUPS_MUST_REPLACE(OSConsoleWrite, WUPS_LOADER_LIBRARY_COREINIT, OSConsoleWrite);
WUPS_MUST_REPLACE(AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, WUPS_LOADER_LIBRARY_NN_ACT, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc);
