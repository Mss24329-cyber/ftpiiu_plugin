// JDRetro Wii U plugin, version 0.6
//
// What it does (only inside Just Dance 2015, title 0005000010179100; in every other game it does nothing):
//
// 1) Just Dance 2015 (Wii U) asks the console's account system for one login token (nn::act::AcquireIndependentServiceToken).
//    Pretendo's account server does not know this game and refuses (error 102-2482). This plugin answers that one call itself
//    and hands the game a plain token. The JDRetro server accepts any token. (Same as version 0.5.)
//
// 2) NEW in 0.6: a "where is the game stuck" report. In the last tests the game froze right after it accepted the JDRetro
//    server's login answer. From the laptop side that cannot be explained, so the console itself reports on its own threads:
//    when the game sends its FIRST packet to the JDRetro server (UDP port 60000), three small helper threads are started
//    (one per processor core). For about 75 seconds they wake up every half second. At a few fixed moments (2, 4, 7, 12, 20,
//    35 and 75 seconds later) one of them lists every thread of the game: its state, where it stopped (program address),
//    what it waits for, and the chain of functions that called it. The list is sent to the laptop (UDP port 4405) and ends
//    up in the tool's log. It only READS memory of the game's thread list; it changes nothing and sends nothing to the internet.
//
// Version 0.6 no longer logs the game's own packets and console messages (0.5 did): that logging ran inside the game's own
// threads, and the last test needs the plugin to stay out of the way as much as possible.
#ifndef JDR_HOST_TEST
#include <wups.h>
#include <coreinit/title.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#else
#include "host_shim.h"
#endif
#include <cstdint>
#include <cstring>

#ifndef JDR_HOST_TEST
WUPS_PLUGIN_NAME("JDRetro Wii U");
WUPS_PLUGIN_DESCRIPTION("Lets Just Dance 2015 (Wii U) log in to a private JDRetro server.");
WUPS_PLUGIN_VERSION("v0.6");
WUPS_PLUGIN_AUTHOR("JDRetro");
WUPS_PLUGIN_LICENSE("MIT");
#endif

static bool isJustDance() {
    const uint64_t id = OSGetTitleID();
    return id == 0x0005000010179100ull;
}

// Address of the laptop that receives the report (192.168.1.209), UDP port 4405: a raw socket address, 16 bytes.
static const uint8_t LOG_ADDR[16] = {16, 2, 0x11, 0x35, 192, 168, 1, 209, 0, 0, 0, 0, 0, 0, 0, 0};

#ifndef JDR_HOST_TEST
static volatile int g_started = 0;   // the report helpers are started only once per plugin load
static void startReporter();       // defined below

// Needed so the plugin can use the game's own network library for its small report socket. It changes nothing.
DECL_FUNCTION(int, socket, int family, int type, int proto) {
    return real_socket(family, type, proto);
}

// The game's UDP packets are sent unchanged. The only thing this does: the first packet to port 60000 (the JDRetro server's
// login port) starts the report helpers once.
DECL_FUNCTION(int, sendto, int fd, const void *buf, int len, int flags, const void *to, int tolen) {
    if (!g_started && to && tolen >= 8 && isJustDance()) {
        const uint8_t *b = (const uint8_t *) to;
        const int port = (b[2] << 8) | b[3];
        if (port == 60000) startReporter();
    }
    return real_sendto(fd, buf, len, flags, to, tolen);
}
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Reading the thread list. Offsets inside the console's thread object (from the Wii U toolchain's own documentation):
//   0x000 saved registers: 0x0c = stack pointer (r1), 0x8c = link register, 0x98 = program address (where it stopped)
//   0x320 thread tag (0x74487244)   0x324 state(1) attributes(1) id(2)   0x328 suspend count   0x32c priority
//   0x35c queue it waits in   0x378 mutex it waits for   0x38c link in the list of all threads (two pointers)
//   0x394 top of its stack   0x398 bottom of its stack   0x39c entry function
// Everything is read as plain 32-bit numbers; a pointer is followed only when it has the thread tag or lies inside the
// thread's own stack, so a wrong guess cannot make the helper read from random places.
// ---------------------------------------------------------------------------------------------------------------------
#ifndef JDR_HOST_TEST
static inline uint32_t rd(uint32_t a) { return *(volatile const uint32_t *) (uintptr_t) a; }
#endif

static const uint32_t JDR_THREAD_TAG = 0x74487244u;
static const int JDR_MAX_THREADS = 64;
static const int JDR_MAX_BACKTRACE = 10;

static bool plausible(uint32_t p) { return (p & 3) == 0 && p >= 0x00010000u && p < 0xFFFF0000u; }

struct JdrLine {
    char text[336];
    int n;
    void reset() { n = 0; }
    void ch(char c) { if (n < (int) sizeof(text) - 1) text[n++] = c; }
    void str(const char *s) { while (*s) ch(*s++); }
    void hex(uint32_t v) { for (int i = 28; i >= 0; i -= 4) ch("0123456789abcdef"[(v >> i) & 15]); }
    void hex2(uint32_t v) { ch("0123456789abcdef"[(v >> 4) & 15]); ch("0123456789abcdef"[v & 15]); }
    void dec(int32_t v) {
        char t[12]; int k = 0;
        const bool neg = v < 0;
        uint32_t u = neg ? (uint32_t) (-(int64_t) v) : (uint32_t) v;
        do { t[k++] = (char) ('0' + u % 10); u /= 10; } while (u);
        if (neg) ch('-');
        while (k) ch(t[--k]);
    }
    void field(const char *name, uint32_t v) { ch(' '); str(name); ch('='); hex(v); }
};

static int g_fd = -1;   // the socket for the report

static void sendLine(JdrLine &o) {
    if (g_fd < 0) return;
    o.text[o.n] = 0;
    real_sendto(g_fd, o.text, o.n, 0, LOG_ADDR, 16);
}

// A thread is accepted only if it carries the thread tag. 'p' may point at the thread itself or at its link inside it.
static void addThread(uint32_t *list, int &cnt, uint32_t p) {
    if (!plausible(p) || cnt >= JDR_MAX_THREADS) return;
    uint32_t base = 0;
    if ((p & 7) == 0 && rd(p + 0x320) == JDR_THREAD_TAG) base = p;
    else if (p > 0x38c + 0x10000 && ((p - 0x38c) & 7) == 0 && rd(p - 0x38c + 0x320) == JDR_THREAD_TAG) base = p - 0x38c;
    if (!base) return;
    for (int i = 0; i < cnt; i++) if (list[i] == base) return;
    list[cnt++] = base;
}

static int collectThreads(uint32_t *list, uint32_t self) {
    int cnt = 0;
    addThread(list, cnt, self);
    for (int i = 0; i < cnt; i++) {          // follow both pointers of the list link; 'cnt' grows while we go
        addThread(list, cnt, rd(list[i] + 0x38c));
        addThread(list, cnt, rd(list[i] + 0x390));
    }
    return cnt;
}

static void describe(JdrLine &o, int run, int idx, uint32_t t) {
    o.reset();
    o.str("[JDR] R"); o.dec(run); o.str(" T"); o.dec(idx); o.ch(' '); o.hex(t);
    const uint32_t w = rd(t + 0x324);
    const uint32_t state = (w >> 24) & 0xff;
    o.str(" st="); o.dec((int32_t) state);
    o.str(" at="); o.hex2((w >> 16) & 0xff);
    o.str(" id="); o.dec((int32_t) (w & 0xffff));
    o.str(" pri="); o.dec((int32_t) rd(t + 0x32c));
    o.str(" su="); o.dec((int32_t) rd(t + 0x328));
    const uint32_t sp = rd(t + 0x0c), lr = rd(t + 0x8c), pc = rd(t + 0x98);
    o.field("pc", pc); o.field("lr", lr); o.field("sp", sp); o.field("ep", rd(t + 0x39c));
    const uint32_t wq = rd(t + 0x35c);              // the queue this thread waits in (0 = none)
    if (wq) {
        o.field("wq", wq);
        if (plausible(wq)) {
            const uint32_t par = rd(wq + 8);        // the object that owns that queue (event, mutex, message queue ...)
            o.field("pa", par);
            if (plausible(par)) o.field("pt", rd(par));   // its tag tells what kind of object it is
        }
    }
    const uint32_t mx = rd(t + 0x378);              // the mutex this thread waits for (0 = none)
    if (mx) {
        o.field("mx", mx);
        if (plausible(mx)) o.field("ow", rd(mx + 0x1c));   // who owns that mutex
    }
    o.str(" bt:");
    const uint32_t hi = rd(t + 0x394), lo = rd(t + 0x398);   // top and bottom of this thread's own stack
    if (state != 0 && hi > lo && (hi - lo) <= 0x2000000u) {
        uint32_t s = sp;
        for (int i = 0; i < JDR_MAX_BACKTRACE; i++) {
            if ((s & 3) != 0 || s < lo || s + 8 > hi) break;
            const uint32_t back = rd(s);
            if ((back & 3) != 0 || back <= s || back < lo || back + 8 > hi) break;
            o.ch(' '); o.hex(rd(back + 4));
            s = back;
        }
    }
}

static void doReport(int run, uint32_t self) {
    uint32_t list[JDR_MAX_THREADS];
    const int cnt = collectThreads(list, self);
    JdrLine o;
    o.reset(); o.str("[JDR] R"); o.dec(run); o.str(" begin: "); o.dec(cnt); o.str(" threads");
    sendLine(o);
    for (int i = 0; i < cnt; i++) { describe(o, run, i, list[i]); sendLine(o); }
    o.reset(); o.str("[JDR] R"); o.dec(run); o.str(" end");
    sendLine(o);
}

// ---------------------------------------------------------------------------------------------------------------------
// The helper threads
// ---------------------------------------------------------------------------------------------------------------------
static const OSTime JDR_HALF_SECOND = 31078125;         // the console's clock runs at 62,156,250 ticks per second
static const int JDR_TOTAL_TICKS = 150;                 // 150 x half a second = 75 seconds, then the helpers end by themselves
static const int JDR_REPORT_AT[] = {4, 8, 14, 24, 40, 70, 150};   // after 2, 4, 7, 12, 20, 35 and 75 seconds

#ifndef JDR_HOST_TEST
static OSThread g_printerThread, g_touch0Thread, g_touch2Thread;
static uint8_t g_printerStack[0x4000] __attribute__((aligned(32)));
static uint8_t g_touch0Stack[0x2000] __attribute__((aligned(32)));
static uint8_t g_touch2Stack[0x2000] __attribute__((aligned(32)));

// Helpers on cores 0 and 2: they only wake up every half second. Waking up with high priority makes the console store the
// current state of whatever the game was running on that core, so the report shows where it really is.
static int touchEntry(int, const char **) {
    for (int i = 0; i < JDR_TOTAL_TICKS; i++) OSSleepTicks(JDR_HALF_SECOND);
    return 0;
}

// Helper on core 1: does the same and also writes the reports.
static int printerEntry(int, const char **) {
    g_fd = real_socket(2, 2, 0);             // 2 = internet addresses, 2 = datagrams
    JdrLine o;
    o.reset(); o.str("[JDR] v0.6 reporter started (reports follow after 2, 4, 7, 12, 20, 35 and 75 seconds)");
    sendLine(o);
    const uint32_t self = (uint32_t) (uintptr_t) OSGetCurrentThread();
    int next = 0, run = 0;
    for (int tick = 1; tick <= JDR_TOTAL_TICKS; tick++) {
        OSSleepTicks(JDR_HALF_SECOND);
        if (next < (int) (sizeof(JDR_REPORT_AT) / sizeof(JDR_REPORT_AT[0])) && tick == JDR_REPORT_AT[next]) {
            next++; run++;
            doReport(run, self);
        }
    }
    o.reset(); o.str("[JDR] reporter finished");
    sendLine(o);
    return 0;
}

// Thread attributes: run on exactly one processor core, and clean up by itself when finished. (Written with explicit casts so it
// compiles with every version of the toolchain headers.)
static OSThreadAttributes oneCore(int coreBit) {
    return (OSThreadAttributes) (coreBit | (int) OS_THREAD_ATTRIB_DETACHED);
}

static void startReporter() {
    if (g_started) return;
    g_started = 1;
    if (OSCreateThread(&g_touch0Thread, touchEntry, 0, nullptr, g_touch0Stack + sizeof(g_touch0Stack), sizeof(g_touch0Stack), 0,
                       oneCore((int) OS_THREAD_ATTRIB_AFFINITY_CPU0))) OSResumeThread(&g_touch0Thread);
    if (OSCreateThread(&g_touch2Thread, touchEntry, 0, nullptr, g_touch2Stack + sizeof(g_touch2Stack), sizeof(g_touch2Stack), 0,
                       oneCore((int) OS_THREAD_ATTRIB_AFFINITY_CPU2))) OSResumeThread(&g_touch2Thread);
    if (OSCreateThread(&g_printerThread, printerEntry, 0, nullptr, g_printerStack + sizeof(g_printerStack), sizeof(g_printerStack), 0,
                       oneCore((int) OS_THREAD_ATTRIB_AFFINITY_CPU1))) OSResumeThread(&g_printerThread);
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
WUPS_MUST_REPLACE(AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, WUPS_LOADER_LIBRARY_NN_ACT, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc);
#endif
