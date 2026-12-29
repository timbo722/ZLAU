// The log over the home network, while the game runs (ZLAU_NET=1, for testing). It needs neither the SD card nor the screen, so it still tells what
// happened when those stand still. The PC asks, this answers: a PC lets answers through its firewall, but not somebody who starts.
// Nothing is sent to anyone who doesn't ask, and nothing can be changed from outside.
// Asked: "ZLAU", from where in the log, from where in the freeze report. Answered: 'L' or 'R', from where, the text. And 'S': how everything is right now.
// With ZLAU_PEEK=1 also "ZPEK", an address, a size (up to 1024), any number: 'P', the address, that memory. Only data, only to read: to look into a core that
// has stopped, while another one still answers.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "nvn/nvn.h"
#include <coreinit/dynload.h>
#include <coreinit/memorymap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#define PORT 4406
#define PIECE 1200u
#define DONT_WAIT 0x20

// Looked up when needed: linked in, the library would start the network before the program, in every build.
static void *function(const char *library, const char *name) {
    OSDynLoad_Module m = NULL;
    void *f = NULL;
    if (OSDynLoad_Acquire(library, &m) != 0 || OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, name, &f) != 0) { printf("net: no %s\n", name); return NULL; }
    return f;
}
// Two of these, on different cores: port 4406, and 4407 for when the first one's core has stopped too (test 234: silence, and no word about why).
static volatile bool ready;
static volatile uint32_t first_beat;
static int serve(int second, void *argv) {
    (void)argv;
    while (second && !ready) OSSleepTicks(OSMillisecondsToTicks(100));
    int (*ac_start)(void) = function("nn_ac.rpl", "ACInitialize"), (*ac_connect)(void) = function("nn_ac.rpl", "ACConnect");
    int (*lib_start)(void) = function("nsysnet.rpl", "socket_lib_init"), (*new_socket)(int, int, int) = function("nsysnet.rpl", "socket");
    int (*bind_to)(int, const void *, int) = function("nsysnet.rpl", "bind"), (*last_error)(void) = function("nsysnet.rpl", "socketlasterr");
    int (*receive)(int, void *, int, int, void *, int *) = function("nsysnet.rpl", "recvfrom");
    int (*send_to)(int, const void *, int, int, const void *, int) = function("nsysnet.rpl", "sendto");
    if (!ac_start || !ac_connect || !lib_start || !new_socket || !bind_to || !receive || !send_to || !last_error) return 0;
    int a = second ? 0 : ac_start(), b = second ? 0 : ac_connect(), c = second ? 0 : lib_start(), s = new_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in here = { .sin_family = AF_INET, .sin_port = (in_port_t)(PORT + second) }, there;
    int r = s < 0 ? -1 : bind_to(s, &here, sizeof here);
    printf("net: started %#x, connected %#x, library %#x, socket %d, bound %d, error %d\n", (unsigned)a, (unsigned)b, (unsigned)c, s, r, r < 0 ? last_error() : 0);
    ready = true;
    if (r < 0) return 0;
    static uint8_t outs[2][(8 + PIECE + 63) & ~63u] __attribute__((aligned(64)));
    static uint32_t asks[2][16] __attribute__((aligned(64)));
    uint8_t *out = outs[second];
    uint32_t *ask = asks[second];
    bool knows = OSIsAddressValid((uint32_t)ask);                 // (Cemu always says no)
    int peek = getenv("ZLAU_PEEK") ? atoi(getenv("ZLAU_PEEK")) : 0;      // 1: data; 2: also the code of the system and of what runs beside us (only what the system calls valid)
    for (;;) {
        OSSleepTicks(OSMillisecondsToTicks(50));
        uint32_t now = (uint32_t)OSTicksToSeconds(OSGetSystemTime());
        if (!second) first_beat = now;
        if (!second || now > first_beat + 5) watch_late();
        int size = sizeof there;
        for (int got; (got = receive(s, ask, sizeof asks[0], DONT_WAIT, &there, &size)) == 12 || got == 16; size = sizeof there) {
            if (got == 16 && ask[0] == 0x5A50454B && peek) {
                uint32_t from = ask[1] & ~3u, n = ask[2] < 1024 ? ask[2] & ~3u : 1024;
                if (((from < 0x10000000 || from >= 0x50000000) && !(peek == 2 && knows)) || !n || (knows && (!OSIsAddressValid(from) || !OSIsAddressValid(from + n - 1)))) n = 0;
                memcpy(out, "P   ", 4);
                memcpy(out + 4, &from, 4);
                for (uint32_t k = 0; k < n; k += 4) *(uint32_t *)(out + 8 + k) = *(const volatile uint32_t *)(from + k);
                send_to(s, out, (int)(8 + n), 0, &there, sizeof there);
                continue;
            }
            if (got != 12 || ask[0] != 0x5A4C4155) continue;
            for (int k = 0; k < 2; k++) {
                uint32_t at = ask[1 + k];
                for (int pieces = 0; pieces < 12; pieces++) {
                    uint32_t from = at, n = k ? watch_report(&from, (char *)out + 8, PIECE) : log_peek(&from, (char *)out + 8, PIECE);
                    if (!n) break;
                    memcpy(out, k ? "R   " : "L   ", 4);
                    memcpy(out + 4, &from, 4);
                    if (send_to(s, out, (int)(8 + n), 0, &there, sizeof there) < 0) break;
                    at = from + n;
                }
            }
            memcpy(out, "S   ", 4);
            memset(out + 4, 0, 4);
            watch_state((char *)out + 8, PIECE);
            send_to(s, out, (int)(8 + strlen((char *)out + 8)), 0, &there, sizeof there);
        }
    }
}
void net_start(void) {
    if (!getenv("ZLAU_NET") || !atoi(getenv("ZLAU_NET"))) return;
    static OSThread t[2];
    static uint8_t stack[2][32 << 10] __attribute__((aligned(16)));
    int core = getenv("ZLAU_NET_CORE") ? atoi(getenv("ZLAU_NET_CORE")) : 2;   // (away from a core that may stop)
    if (core < 0 || core > 2) core = 2;
    int other = core == 2 ? 0 : 2;
    printf("net: on core %d, and on core %d\n", core, other);
    first_beat = (uint32_t)OSTicksToSeconds(OSGetSystemTime());
    for (int k = 0; k < 2; k++) {
        OSCreateThread(&t[k], serve, k, NULL, stack[k] + sizeof stack[k], sizeof stack[k], 2, (OSThreadAttributes)(1 << (k ? other : core)));
        OSSetThreadName(&t[k], k ? "net 2" : "net");
        OSResumeThread(&t[k]);
    }
}
