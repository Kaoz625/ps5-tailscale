// Tailscale launcher app for PS4 (GoldHEN). Sends the embedded payload to GoldHEN's
// payload loader on 127.0.0.1:9090 and exits. Blazing, 29 Nov 2026.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/select.h>
#include <errno.h>
#include <orbis/libkernel.h>

int sceSystemServiceLoadExec(const char *path, const char *args[]);
static void quit(void) { sceSystemServiceLoadExec("exit", NULL); for (;;) sleep(60); }
#define PAYLOAD "/app0/assets/misc/tailscale-ps4.elf"

static void notify(const char *msg) {
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof req);
    req.type = NotificationRequest;
    req.targetId = -1;
    strncpy(req.message, msg, sizeof(req.message) - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

static void logline(const char *msg) {
    FILE *f = fopen("/data/tailscale-app.log", "a");
    if (f) { fprintf(f, "%s\n", msg); fclose(f); }
}

static void say(const char *msg) { notify(msg); logline(msg); }


static int port_up(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0); if (s < 0) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(0x7f000001);
    int ok = connect(s, (struct sockaddr *)&a, sizeof a) == 0; close(s); return ok;
}

// Show the last `want` lines of a log file as notifications (photographable on the TV).
static void show_tail(const char *path, const char *tag, int want) {
    FILE *f = fopen(path, "rb");
    char msg[1024];
    if (!f) { snprintf(msg, sizeof msg, "%s: no file %s", tag, path); say(msg); sleep(3); return; }
    static char buf[16384];
    fseek(f, 0, SEEK_END); long n = ftell(f); long from = n > (long)sizeof(buf) - 1 ? n - (long)sizeof(buf) + 1 : 0;
    fseek(f, from, SEEK_SET); size_t r = fread(buf, 1, sizeof(buf) - 1, f); buf[r] = 0; fclose(f);
    char *lines[64]; int cnt = 0;
    for (char *p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) { if (cnt == 64) { memmove(lines, lines + 1, 63 * sizeof(char *)); cnt = 63; } lines[cnt++] = p; }
    int start = cnt > want ? cnt - want : 0;
    for (int i = start; i < cnt; i++) { snprintf(msg, sizeof msg, "%s %d/%d: %.200s", tag, i - start + 1, cnt - start, lines[i]); say(msg); sleep(4); }
}

static int tcp_local(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0); if (s < 0) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(0x7f000001);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return -1; }
    return s;
}
// Copy whatever GoldHEN's klog server sends to /data/tailscale-klog.txt for `secs` seconds.
static long klog_capture(int k, FILE *out, int secs) {
    long total = 0; char b[4096];
    time_t end = time(NULL) + secs;
    while (k >= 0 && time(NULL) < end) {
        fd_set r; FD_ZERO(&r); FD_SET(k, &r);
        struct timeval tv = {1, 0};
        int n = select(k + 1, &r, NULL, NULL, &tv);
        if (n > 0) { ssize_t g = recv(k, b, sizeof b, 0); if (g <= 0) break; fwrite(b, 1, g, out); fflush(out); total += g; }
    }
    return total;
}

int main(void) {
    char buf[256];
    logline("app start v1.03");
    FILE *f = fopen(PAYLOAD, "rb");
    if (!f) { say("Tailscale: payload missing in app"); sleep(4); quit(); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *data = malloc(n);
    if (!data || fread(data, 1, n, f) != (size_t)n) { fclose(f); say("Tailscale: could not read payload"); sleep(4); quit(); return 1; }
    fclose(f);

    logline("payload read");
    int klog = tcp_local(3232);
    FILE *kout = fopen("/data/tailscale-klog.txt", "w");
    if (kout) fprintf(kout, "== klog capture, app v1.03, klog server %s ==\n", klog >= 0 ? "connected" : "NOT reachable (turn on KLog Server in GoldHEN)");
    say(klog >= 0 ? "Tailscale: recording GoldHEN KLog" : "Tailscale: KLog Server is off - turn it on in GoldHEN Server Settings for a full log");
    if (kout && klog >= 0) klog_capture(klog, kout, 2);
    int s = -1, ok = 0;
    for (int attempt = 0; attempt < 5 && !ok; attempt++) {
        s = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        a.sin_family = AF_INET; a.sin_port = htons(9090); a.sin_addr.s_addr = htonl(0x7f000001);
        if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a) == 0) ok = 1;
        else { if (s >= 0) close(s); sleep(1); }
    }
    if (!ok) { say("Tailscale: GoldHEN payload loader (port 9090) is off. Turn it on in GoldHEN Settings > Server Settings"); sleep(6); quit(); return 1; }

    long sent = 0;
    while (sent < n) {
        ssize_t w = send(s, data + sent, n - sent, 0);
        if (w <= 0) break;
        sent += w;
    }
    close(s);
    free(data);
    if (sent != n) { snprintf(buf, sizeof buf, "Tailscale: send stopped at %ld of %ld bytes", sent, n); say(buf); sleep(6); quit(); return 1; }
    snprintf(buf, sizeof buf, "Tailscale: sent %ld bytes to GoldHEN. Checking it stays up (20 s)...", n);
    say(buf);
    int up = 0;
    for (int i = 0; i < 20 && !up; i++) { if (kout && klog >= 0) klog_capture(klog, kout, 1); else sleep(1); up = port_up(8090); }
    if (kout && klog >= 0) klog_capture(klog, kout, 5);
    if (kout) { fprintf(kout, "== end ==\n"); fclose(kout); kout = NULL; }
    if (klog >= 0) close(klog);
    if (up) { sleep(8); up = port_up(8090); }
    if (up) {
        say("Tailscale: RUNNING. On your phone open http://192.168.1.165:8090 and tap the login link");
        sleep(6);
    } else {
        say("Tailscale: NOT running. Showing its log - take photos");
        sleep(4);
        show_tail("/data/tailscale/launcher.log", "launcher", 6);
        show_tail("/data/tailscale/tailscale.log", "daemon", 4);
        say("Tailscale: end. Open /data/tailscale-klog.txt in PS4-Xplorer and photograph it for Claude");
        sleep(6);
    }
    quit();
    return 0;
}
