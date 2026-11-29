// Tailscale launcher app for PS4 (GoldHEN). Sends the embedded payload to GoldHEN's
// payload loader on 127.0.0.1:9090 and exits. Blazing, 29 Nov 2026.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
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

int main(void) {
    char buf[256];
    logline("app start v1.01");
    FILE *f = fopen(PAYLOAD, "rb");
    if (!f) { say("Tailscale: payload missing in app"); sleep(4); quit(); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *data = malloc(n);
    if (!data || fread(data, 1, n, f) != (size_t)n) { fclose(f); say("Tailscale: could not read payload"); sleep(4); quit(); return 1; }
    fclose(f);

    logline("payload read");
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
    snprintf(buf, sizeof buf, "Tailscale: started (%ld bytes sent to GoldHEN). Open http://<PS4 IP>:8090 to log in", n);
    say(buf);
    sleep(5);
    quit();
    return 0;
}
