// JDRetro Wii U plugin, version 0.3
//
// 1) Just Dance 2015 (Wii U) asks the console's account system for one login token (nn::act::AcquireIndependentServiceToken).
//    Pretendo's account server does not know this game and refuses (error 102-2482). This plugin answers that one call itself,
//    only inside Just Dance, and hands the game a plain token. The JDRetro server accepts any token.
// 2) Diagnostics: inside Just Dance only, it reports the game's network connections and its console messages to the laptop
//    (UDP port 4405), so we can see what the game tries to do. It does not change any traffic.
#include <wups.h>
#include <coreinit/title.h>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdarg>

WUPS_PLUGIN_NAME("JDRetro Wii U");
WUPS_PLUGIN_DESCRIPTION("Lets Just Dance 2015 (Wii U) log in to a private JDRetro server.");
WUPS_PLUGIN_VERSION("v0.3");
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

static void describe(const char *what, int fd, const void *sa, int len, int extra);
static void rawLog(const char *text);

DECL_FUNCTION(int, socket, int family, int type, int proto) {
    return real_socket(family, type, proto);
}
DECL_FUNCTION(int, sendto, int fd, const void *buf, int len, int flags, const void *to, int tolen) {
    if (isJustDance() && !g_inLog) describe("sendto", fd, to, tolen, len);
    return real_sendto(fd, buf, len, flags, to, tolen);
}
DECL_FUNCTION(int, connect, int fd, void *addr, int addrlen) {
    int r = real_connect(fd, addr, addrlen);
    if (isJustDance() && !g_inLog) describe("connect", fd, addr, addrlen, r);
    return r;
}

static void rawLog(const char *text) {
    if (g_inLog) return;
    g_inLog = 1;
    if (g_logfd < 0) g_logfd = real_socket(2, 2, 0);
    if (g_logfd >= 0) real_sendto(g_logfd, text, (int) strlen(text), 0, LOG_ADDR, 16);
    g_inLog = 0;
}
static void dlog(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    rawLog(line);
}
static void describe(const char *what, int fd, const void *sa, int len, int extra) {
    if (!sa || len < 8) { dlog("[JDR] %s fd=%d (no address) %d", what, fd, extra); return; }
    const uint8_t *b = (const uint8_t *) sa;
    dlog("[JDR] %s fd=%d family=%d %d.%d.%d.%d:%d  %d", what, fd, b[1], b[4], b[5], b[6], b[7], (b[2] << 8) | b[3], extra);
}

// The game's own console messages (if it prints any).
DECL_FUNCTION(void, OSConsoleWrite, const char *msg, uint32_t size) {
    if (isJustDance() && msg && size > 0 && size < 200) {
        char line[220];
        memcpy(line, "[JDR] game: ", 12);
        memcpy(line + 12, msg, size);
        line[12 + size] = 0;
        rawLog(line);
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
WUPS_MUST_REPLACE(connect, WUPS_LOADER_LIBRARY_NSYSNET, connect);
WUPS_MUST_REPLACE(OSConsoleWrite, WUPS_LOADER_LIBRARY_COREINIT, OSConsoleWrite);
WUPS_MUST_REPLACE(AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, WUPS_LOADER_LIBRARY_NN_ACT, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc);
