// JDRetro Wii U plugin, version 0.7 ("flight recorder")
//
// What it does (only inside Just Dance 2015, title 0005000010179100; in every other game it does nothing):
//
// 1) Just Dance 2015 (Wii U) asks the console's account system for one login token (nn::act::AcquireIndependentServiceToken).
//    Pretendo's account server does not know this game and refuses (error 102-2482). This plugin answers that one call itself
//    and hands the game a plain token. The JDRetro server accepts any token. (Same as versions 0.5 and 0.6.)
//
// 2) NEW in 0.7: a "flight recorder" for the freeze. In the last two tests the game froze right after it accepted the JDRetro
//    server's login answer, and the helper of version 0.6 never got to report anything. So now:
//      - when the game sends its FIRST packet to the JDRetro server (UDP port 60000), three small helper threads are started,
//        one on each processor core of the console;
//      - they wake up every 40 milliseconds for 3 seconds, then more slowly until about 76 seconds, and each time one of them
//        sends the laptop a short note about what the game is doing: every thread that is running, and at some moments every
//        thread of the game (where it is, what it waits for, the chain of functions that called it);
//      - every note also says which of the three helpers were still alive, so the log shows if one processor core got stuck;
//      - if the game stops itself with an error message (OSPanic / OSFatal) or crashes (exception), that is reported at once,
//        before anything else happens.
//    The notes go to the laptop only (UDP port 4405) and end up in the tool's log. The plugin only READS the game's thread
//    list; it changes nothing in the game and sends nothing to the internet.
#ifndef JDR_HOST_TEST
#include <wups.h>
#include <coreinit/title.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/exception.h>
#else
#include "host_shim.h"
#endif
#include <cstdint>
#include <cstring>

#ifndef JDR_HOST_TEST
WUPS_PLUGIN_NAME("JDRetro Wii U");
WUPS_PLUGIN_DESCRIPTION("Lets Just Dance 2015 (Wii U) log in to a private JDRetro server.");
WUPS_PLUGIN_VERSION("v0.7");
WUPS_PLUGIN_AUTHOR("JDRetro");
WUPS_PLUGIN_LICENSE("MIT");
#endif

static bool isJustDance() {
    const uint64_t id = OSGetTitleID();
    return id == 0x0005000010179100ull;
}

// Address of the laptop that receives the notes (192.168.1.209), UDP port 4405: a raw socket address, 16 bytes.
static const uint8_t LOG_ADDR[16] = {16, 2, 0x11, 0x35, 192, 168, 1, 209, 0, 0, 0, 0, 0, 0, 0, 0};

#ifndef JDR_HOST_TEST
static volatile int g_started = 0;   // the helpers are started only once per plugin load
static void startReporter();         // defined below

// Needed so the plugin can use the game's own network library for its small report socket. It changes nothing.
DECL_FUNCTION(int, socket, int family, int type, int proto) {
    return real_socket(family, type, proto);
}

// The game's UDP packets are sent unchanged. The only thing this does: the first packet to port 60000 (the JDRetro server's
// login port) starts the helpers once.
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
static inline uint8_t rdb(uint32_t a) { return *(volatile const uint8_t *) (uintptr_t) a; }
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
    // A text that the game itself passed to OSPanic / OSFatal (a fixed message of the game, not something the plugin invents).
    void gameText(uint32_t addr, int maxChars) {
        if (addr < 0x02000000u || addr >= 0x50000000u) { ch('?'); return; }
        for (int i = 0; i < maxChars; i++) {
            const uint8_t c = rdb(addr + (uint32_t) i);
            if (c == 0) break;
            ch((c >= 0x20 && c < 0x7f) ? (char) c : '.');
        }
    }
};

static int g_fd = -1;   // the socket for the notes

static void sendBytes(const char *p, int n) {
    if (g_fd < 0 || n <= 0) return;
    real_sendto(g_fd, p, n, 0, LOG_ADDR, 16);
}

// Several short lines travel together in one packet (the laptop tool splits them again).
struct JdrBatch {
    char buf[1300];
    int n;
    void begin() { n = 0; }
    void flush() { if (n > 0) sendBytes(buf, n); n = 0; }
    void add(const JdrLine &l) {
        if (n + l.n + 1 > (int) sizeof(buf)) flush();
        if (l.n + 1 > (int) sizeof(buf)) return;
        for (int i = 0; i < l.n; i++) buf[n++] = l.text[i];
        buf[n++] = '\n';
    }
};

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

// The chain of functions that called the current one: walks the saved stack frames, but only inside the thread's own stack.
static void appendBacktrace(JdrLine &o, uint32_t sp, uint32_t thread) {
    o.str(" bt:");
    const uint32_t hi = rd(thread + 0x394), lo = rd(thread + 0x398);   // top and bottom of this thread's own stack
    if (hi > lo && (hi - lo) <= 0x2000000u) {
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

static void describe(JdrLine &o, char tag, int run, int idx, uint32_t t) {
    o.reset();
    o.str("[JDR] "); o.ch(tag); o.dec(run); o.str(" T"); o.dec(idx); o.ch(' '); o.hex(t);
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
    if (state != 0) appendBacktrace(o, sp, t); else o.str(" bt:");
}

// ---------------------------------------------------------------------------------------------------------------------
// The schedule: 99 moments ("slots"). 40 ms apart for the first 3 seconds, then slower; the last one is at 76 seconds.
// ---------------------------------------------------------------------------------------------------------------------
#ifndef JDR_TICKS_PER_MS
#define JDR_TICKS_PER_MS 62156          // the console's clock runs at 62,156,250 ticks per second
#endif
#ifndef JDR_TIME_DIV
#define JDR_TIME_DIV 1                  // (only the computer test makes time run faster)
#endif
static const int JDR_SLOTS = 99;

static OSTime msTicks(uint32_t ms) { return (OSTime) ms * JDR_TICKS_PER_MS / JDR_TIME_DIV; }

static uint32_t slotMs(int k) {
    if (k <= 75) return 40u * (uint32_t) k;                       // 40 ms ... 3 s
    if (k <= 83) return 3000u + 250u * (uint32_t) (k - 75);       // 3.25 s ... 5 s
    if (k <= 90) return 5000u + 1000u * (uint32_t) (k - 83);      // 6 s ... 12 s
    if (k <= 98) return 12000u + 3000u * (uint32_t) (k - 90);     // 15 s ... 36 s
    return 76000u;
}

// At these moments every thread is listed. At all others only the threads that are running or ready to run.
static bool isFullSlot(int k) {
    if (k == 1) return true;
    if (k <= 72) return (k % 12) == 0;
    return k == 76 || k == 78 || k == 80 || k == 83 || k == 84 || k == 86 || k == 90 || k == 91 || k == 93 || k == 95 || k == 98 || k == 99;
}

static volatile uint32_t g_alive[3];                 // for each helper: the last moment it reached
static volatile uint32_t g_slotTaken[JDR_SLOTS + 2]; // set by the helper that writes the note for a moment
static uint32_t g_skip[3];                           // the helpers' own threads (not listed)
static OSTime g_t0;                                  // start time

static bool isSkip(uint32_t t) { return t == g_skip[0] || t == g_skip[1] || t == g_skip[2]; }

static void snapshot(int k, int core) {
    uint32_t list[JDR_MAX_THREADS];
    const uint32_t self = (uint32_t) (uintptr_t) OSGetCurrentThread();
    const int cnt = collectThreads(list, self);
    const bool full = isFullSlot(k);
    const OSTime now = OSGetTime();
    JdrLine o;
    JdrBatch b;
    b.begin();
    o.reset();
    o.str("[JDR] S"); o.dec(k); o.str(" tk="); o.hex((uint32_t) ((uint64_t) now >> 32)); o.hex((uint32_t) now);
    o.str(" al="); o.dec((int32_t) g_alive[0]); o.ch(','); o.dec((int32_t) g_alive[1]); o.ch(','); o.dec((int32_t) g_alive[2]);
    o.str(" n="); o.dec(cnt); o.str(" by=c"); o.dec(core); o.str(full ? " full" : " run");
    b.add(o);
    for (int i = 0; i < cnt; i++) {
        if (isSkip(list[i])) continue;
        const uint32_t st = (rd(list[i] + 0x324) >> 24) & 0xff;
        if (!full && st != 1 && st != 2) continue;
        describe(o, 'S', k, i, list[i]);
        b.add(o);
    }
    b.flush();
}

// One helper per processor core (core = 0, 1 or 2). Core 1 writes the notes; the others wake up at the same moment (which makes
// the console save the current state of whatever the game was running on their core) and write the note only if the helper
// of core 1 has not done it a few milliseconds later. So if one core is stuck, the others still report.
static int samplerEntry(int core, const char **) {
    if (core < 0 || core > 2) return 0;
    for (int k = 1; k <= JDR_SLOTS; k++) {
        const OSTime target = g_t0 + msTicks(slotMs(k));
        const OSTime now = OSGetTime();
        if (target > now) OSSleepTicks(target - now);
        g_alive[core] = (uint32_t) k;
        if (now > target + msTicks(500)) continue;               // far too late (the core was stuck): skip this moment
        OSSleepTicks(msTicks(core == 1 ? 1 : (core == 0 ? 8 : 16)));
        if (g_slotTaken[k]) continue;
        g_slotTaken[k] = 1;
        snapshot(k, core);
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Things that must be reported immediately: the game stopping itself, or crashing.
// ---------------------------------------------------------------------------------------------------------------------
static void sendNow(const JdrLine &o) {
    if (g_fd < 0) g_fd = real_socket(2, 2, 0);
    sendBytes(o.text, o.n);
}

static volatile int g_inReport = 0;

// An exception (crash) in any thread of the game: the plugin writes down where it happened and lets the system go on as usual.
static BOOL handleException(OSContext *ctx, const char *kind) {
    if (g_inReport) return 0;
    g_inReport = 1;
    const uint32_t c = (uint32_t) (uintptr_t) ctx;
    JdrLine o;
    o.reset();
    o.str("[JDR] EXC "); o.str(kind);
    if (plausible(c)) {
        o.field("srr0", rd(c + 0x98)); o.field("srr1", rd(c + 0x9c)); o.field("lr", rd(c + 0x8c)); o.field("ctr", rd(c + 0x90));
        o.field("sp", rd(c + 0x0c)); o.field("x0", rd(c + 0xa0)); o.field("x1", rd(c + 0xa4));
        o.field("r3", rd(c + 0x14)); o.field("r4", rd(c + 0x18)); o.field("r5", rd(c + 0x1c));
        const uint32_t thread = (uint32_t) (uintptr_t) OSGetCurrentThread();
        if (plausible(thread)) { o.field("thr", thread); appendBacktrace(o, rd(c + 0x0c), thread); }
    }
    sendNow(o);
    g_inReport = 0;
    return 0;                                  // 0 = not handled here (a handler that was installed earlier is still asked afterwards)
}
#ifndef JDR_HOST_TEST
typedef BOOL (*JdrExcFn)(OSContext *);
static JdrExcFn g_prevExc[4];                // whatever handler was installed before ours: it is still called afterwards
static BOOL onDsi(OSContext *c) { handleException(c, "DSI"); return g_prevExc[0] ? g_prevExc[0](c) : 0; }
static BOOL onIsi(OSContext *c) { handleException(c, "ISI"); return g_prevExc[1] ? g_prevExc[1](c) : 0; }
static BOOL onAlign(OSContext *c) { handleException(c, "ALIGN"); return g_prevExc[2] ? g_prevExc[2](c) : 0; }
static BOOL onProgram(OSContext *c) { handleException(c, "PROGRAM"); return g_prevExc[3] ? g_prevExc[3](c) : 0; }

// Works with both spellings of the toolchain's declaration (first parameter a number or a named type).
template <typename R, typename A, typename B, typename C>
static JdrExcFn installOne(R (*setter)(A, B, C), int mode, int type, BOOL (*cb)(OSContext *)) {
    return (JdrExcFn) setter((A) mode, (B) type, (C) cb);
}
static void installExceptionReports() {
    g_prevExc[0] = installOne(OSSetExceptionCallbackEx, 4, 2, onDsi);       // 4 = all threads on all cores; 2 = data access error
    g_prevExc[1] = installOne(OSSetExceptionCallbackEx, 4, 3, onIsi);       // 3 = instruction fetch error
    g_prevExc[2] = installOne(OSSetExceptionCallbackEx, 4, 5, onAlign);     // 5 = alignment error
    g_prevExc[3] = installOne(OSSetExceptionCallbackEx, 4, 6, onProgram);   // 6 = program error (bad instruction, trap)
}

// The game stops itself with a message (a failed internal check). The message is sent first, then the game's own function runs.
DECL_FUNCTION(void, OSPanic, const char *file, uint32_t line, const char *fmt, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    if (!g_inReport && isJustDance()) {
        g_inReport = 1;
        JdrLine o;
        o.reset();
        o.str("[JDR] PANIC line="); o.dec((int32_t) line);
        o.str(" file="); o.gameText((uint32_t) (uintptr_t) file, 100);
        o.str(" fmt="); o.gameText((uint32_t) (uintptr_t) fmt, 100);
        o.field("a0", a0); o.field("a1", a1); o.field("a2", a2); o.field("a3", a3);
        sendNow(o);
        g_inReport = 0;
    }
    real_OSPanic(file, line, fmt, a0, a1, a2, a3);
}

DECL_FUNCTION(void, OSFatal, const char *msg) {
    if (!g_inReport && isJustDance()) {
        g_inReport = 1;
        JdrLine o;
        o.reset();
        o.str("[JDR] FATAL msg="); o.gameText((uint32_t) (uintptr_t) msg, 120);
        sendNow(o);
        g_inReport = 0;
    }
    real_OSFatal(msg);
}

// ---------------------------------------------------------------------------------------------------------------------
// The helper threads
// ---------------------------------------------------------------------------------------------------------------------
static OSThread g_thread[3];
static uint8_t g_stack0[0x4000] __attribute__((aligned(32)));
static uint8_t g_stack1[0x4000] __attribute__((aligned(32)));
static uint8_t g_stack2[0x4000] __attribute__((aligned(32)));

// Thread attributes: run on exactly one processor core (coreBit 1, 2 or 4), and clean up by itself when finished. (Written with
// explicit casts so it compiles with every version of the toolchain headers.)
static OSThreadAttributes oneCore(int coreBit) {
    return (OSThreadAttributes) (coreBit | (int) OS_THREAD_ATTRIB_DETACHED);
}

static void startReporter() {
    if (g_started) return;
    g_started = 1;
    g_t0 = OSGetTime();
    if (g_fd < 0) g_fd = real_socket(2, 2, 0);             // 2 = internet addresses, 2 = datagrams
    for (int c = 0; c < 3; c++) g_skip[c] = (uint32_t) (uintptr_t) &g_thread[c];
    JdrLine o;
    o.reset();
    o.str("[JDR] v0.7 recorder started: notes every 40 ms for 3 s, then slower until 76 s; PANIC / FATAL / EXC lines come at once");
    sendNow(o);
    installExceptionReports();
    uint8_t *stacks[3] = {g_stack0, g_stack1, g_stack2};
    for (int c = 0; c < 3; c++) {
        if (OSCreateThread(&g_thread[c], samplerEntry, c, nullptr, stacks[c] + 0x4000, 0x4000, 0, oneCore(1 << c))) OSResumeThread(&g_thread[c]);
    }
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
WUPS_MUST_REPLACE(OSPanic, WUPS_LOADER_LIBRARY_COREINIT, OSPanic);
WUPS_MUST_REPLACE(OSFatal, WUPS_LOADER_LIBRARY_COREINIT, OSFatal);
WUPS_MUST_REPLACE(AcquireIndependentServiceToken__Q2_2nn3actFPcPCc, WUPS_LOADER_LIBRARY_NN_ACT, AcquireIndependentServiceToken__Q2_2nn3actFPcPCc);
#endif
