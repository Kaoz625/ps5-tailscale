/* PS4 stage 2: runs in a fresh process that stage 1 (stage1.c) spawned with
 * the elfldr technique, with root, the real root directory and prison0
 * already set. It prepares the process and hands control to the Go program
 * that stage 1 left in /data/tailscale/go-<version>.bin.
 *
 * Build with -DTS_VERSION="\"x.y.z\"". */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

#include <ps4/kernel.h>

#include "fnv.h"
#include "goload.h"
#include "report.h"

#ifndef TS_VERSION
#error "TS_VERSION must be defined"
#endif

/* The PS4 has 8 Jaguar cores and games get 6 to 7 of them. This is a
 * background service. */
#ifndef GO_MAXPROCS
#define GO_MAXPROCS "2"
#endif

#define SYS_sigaction 416
#define SYS_thr_self 432
#define SYS_thr_kill 433
#define SYS_rtprio_thread 466

#define RTP_LOOKUP 0
#define RTP_SET 1
#define RTP_PRIO_REALTIME 2 /* round-robin */
#define RTP_PRIO_NORMAL 3   /* time-sharing */
#define RTP_PRIO_FIFO 10
#define SONY_PRIO_DEFAULT 700
#define SONY_PRIO_LOWEST 767

struct rtprio {
  unsigned short type;
  unsigned short prio;
};

static long
raw_syscall3(long n, long a, long b, long c) {
  unsigned char failed;
  __asm__ volatile("syscall; setc %1" : "+a"(n), "=q"(failed) : "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
  return failed ? -n : n;
}

static int
high_priority_requested(void) {
  char buf[16] = {0};
  FILE *f = fopen("/data/tailscale/priority", "r");

  if (!f) {
    return 0;
  }
  fgets(buf, sizeof(buf), f);
  fclose(f);
  return !strncmp(buf, "high", 4);
}

/* Same policy as the PS5 launcher (see launcher/main.c): leave any real-time
 * class before Go starts threads, so that a busy goroutine cannot keep the
 * system's own threads off the CPU. The PS5 measurements were class 10/700
 * at start and Sony's 256..767 priority range; the PS4 is assumed to match
 * (UNVERIFIED), and whatever happens is read back and logged. Time-sharing
 * at any priority is accepted, because a time-sharing thread is always
 * preempted by real-time ones. */
static int
leave_realtime_class(void) {
  static const struct rtprio choices[] = {
      {RTP_PRIO_REALTIME, SONY_PRIO_DEFAULT}, /* only with the "high" setting */
      {RTP_PRIO_NORMAL, SONY_PRIO_LOWEST},
      {RTP_PRIO_REALTIME, SONY_PRIO_LOWEST},
      {RTP_PRIO_NORMAL, 31}, /* stock FreeBSD range, in case Sony's is not used here */
  };
  struct rtprio before = {0}, after = {0};
  int ok = 0;

  raw_syscall3(SYS_rtprio_thread, RTP_LOOKUP, 0, (long)&before);
  for (size_t i = high_priority_requested() ? 0 : 1; i < sizeof(choices) / sizeof(choices[0]) && !ok; i++) {
    struct rtprio want = choices[i];
    raw_syscall3(SYS_rtprio_thread, RTP_SET, 0, (long)&want);
    raw_syscall3(SYS_rtprio_thread, RTP_LOOKUP, 0, (long)&after);
    ok = after.type == choices[i].type && after.prio == choices[i].prio;
  }
  if (!ok && after.type == RTP_PRIO_NORMAL) {
    ok = 1;
  }
  report_log("launcher: scheduling class %u/%u -> %u/%u%s", before.type, before.prio, after.type, after.prio,
             ok ? "" : " (not accepted)");
  return ok ? 0 : -1;
}

/* Where is the machine context inside the ucontext the kernel hands a signal
 * handler? Stock FreeBSD: right after the 16 byte signal mask (offset 16).
 * PS5: 48 bytes later (offset 64). PS4: not known, so it is measured: four
 * callee-saved registers are loaded with marker values, the thread sends
 * itself a signal through a raw syscall, and the handler looks for the
 * markers. In FreeBSD's mcontext r12..r15 sit at offsets 96..120.
 *
 * The handler is installed with the raw sigaction syscall, as the Go runtime
 * does, so that it sees the same ucontext Go will see. */
#define MARK_R12 0x5053344d43545831ull /* "PS4MCTX1" */
#define MARK_R13 0x5053344d43545832ull
#define MARK_R14 0x5053344d43545833ull
#define MARK_R15 0x5053344d43545834ull
#define MCTX_R12_OFFSET 96
#define MCTX_GUESS (16 + 48) /* the PS5 value, used if the probe fails */

static volatile long probe_result = -1;

static void
probe_handler(int sig, siginfo_t *info, void *uctx) {
  const uint64_t *w = uctx;

  (void)sig;
  (void)info;
  for (int i = 0; i + 3 < 128; i++) {
    if (w[i] == MARK_R12 && w[i + 1] == MARK_R13 && w[i + 2] == MARK_R14 && w[i + 3] == MARK_R15) {
      probe_result = (long)i * 8 - MCTX_R12_OFFSET;
      return;
    }
  }
  probe_result = -2;
}

static unsigned long
probe_mcontext_offset(void) {
  struct sigaction sa, old;
  long tid = 0;

  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = probe_handler;
  sa.sa_flags = SA_SIGINFO;
  if (raw_syscall3(SYS_sigaction, SIGUSR1, (long)&sa, (long)&old) < 0) {
    report_log("launcher: ucontext probe: sigaction failed; assuming offset %d (UNVERIFIED)", MCTX_GUESS);
    return MCTX_GUESS;
  }
  raw_syscall3(SYS_thr_self, (long)&tid, 0, 0);

  {
    register uint64_t r12 __asm__("r12") = MARK_R12;
    register uint64_t r13 __asm__("r13") = MARK_R13;
    register uint64_t r14 __asm__("r14") = MARK_R14;
    register uint64_t r15 __asm__("r15") = MARK_R15;
    long n = SYS_thr_kill;
    __asm__ volatile("syscall"
                     : "+a"(n)
                     : "D"(tid), "S"((long)SIGUSR1), "r"(r12), "r"(r13), "r"(r14), "r"(r15)
                     : "rcx", "r11", "rdx", "memory", "cc");
  }

  raw_syscall3(SYS_sigaction, SIGUSR1, (long)&old, 0);

  long off = probe_result;
  if (off >= 16 && off <= 256 && off % 8 == 0) {
    report_log("launcher: ucontext probe: machine context at offset %ld (FreeBSD 16, PS5 64)", off);
    return (unsigned long)off;
  }
  report_log("launcher: ucontext probe gave %ld; assuming offset %d (UNVERIFIED)", off, MCTX_GUESS);
  return MCTX_GUESS;
}

static unsigned long
kernel_page_size(void) {
  int mib[2] = {CTL_HW, HW_PAGESIZE};
  int pagesize = 0;
  size_t len = sizeof(pagesize);

  if (sysctl(mib, 2, &pagesize, &len, 0, 0) || pagesize <= 0) {
    return 0x4000;
  }
  return (unsigned long)pagesize;
}

/* Reads the Go program stage 1 left on /data into anonymous memory and
 * checks it against the sum written next to it. */
static uint8_t *
read_go_image(size_t *size_out) {
  struct stat st;
  uint8_t *buf;
  size_t done = 0;
  char want[40] = {0};
  int fd;

  if ((fd = open(GO_IMAGE_PATH, O_RDONLY)) < 0) {
    report_fail("launcher: %s is missing (%s). Send tailscale-ps4.elf, not the lite payload, once.",
                GO_IMAGE_PATH, strerror(errno));
    return 0;
  }
  if (fstat(fd, &st) || st.st_size < 4096) {
    report_fail("launcher: %s is empty or unreadable", GO_IMAGE_PATH);
    close(fd);
    return 0;
  }
  buf = mmap(0, st.st_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (buf == MAP_FAILED) {
    report_fail("launcher: no memory to read the Go program (%lld bytes)", (long long)st.st_size);
    close(fd);
    return 0;
  }
  while (done < (size_t)st.st_size) {
    ssize_t n = read(fd, buf + done, st.st_size - done);
    if (n <= 0) {
      report_fail("launcher: reading %s: %s", GO_IMAGE_PATH, n ? strerror(errno) : "short file");
      close(fd);
      return 0;
    }
    done += n;
  }
  close(fd);

  if ((fd = open(GO_IMAGE_SUM, O_RDONLY)) >= 0) {
    read(fd, want, sizeof(want) - 1);
    close(fd);
    char have[40];
    snprintf(have, sizeof(have), "%016llx %zu", (unsigned long long)fnv64(buf, done), done);
    if (strncmp(have, want, strlen(have))) {
      report_fail("launcher: %s does not match its checksum (have %s, want %.39s); send tailscale-ps4.elf again",
                  GO_IMAGE_PATH, have, want);
      return 0;
    }
  } else {
    report_log("launcher: no checksum file next to %s, not checked", GO_IMAGE_PATH);
  }
  *size_out = done;
  return buf;
}

/* The firmware is not known in advance, so it is written to the log every
 * start and shown on screen once (again if it changes): the SDK's version
 * word, kern.osreldate and kern.version's first line. */
#define FW_SEEN_FILE "/data/tailscale/firmware-seen"

static void
report_firmware(void) {
  unsigned int fw = kernel_get_fw_version();
  int mib[2] = {CTL_KERN, KERN_OSRELDATE};
  int osreldate = 0;
  size_t len = sizeof(osreldate);
  char kver[160] = "";
  size_t klen = sizeof(kver) - 1;
  int kmib[2] = {CTL_KERN, KERN_VERSION};
  char line[256], seen[256] = {0};
  int fd;

  sysctl(mib, 2, &osreldate, &len, 0, 0);
  if (sysctl(kmib, 2, kver, &klen, 0, 0)) {
    kver[0] = 0;
  }
  kver[strcspn(kver, "\n")] = 0;
  snprintf(line, sizeof(line), "firmware %x.%02x (sdk word %#010x), kern.osreldate %d, kernel \"%s\"", fw >> 24,
           (fw >> 16) & 0xff, fw, osreldate, kver);
  report_log("launcher: %s", line);

  if ((fd = open(FW_SEEN_FILE, O_RDONLY)) >= 0) {
    read(fd, seen, sizeof(seen) - 1);
    close(fd);
  }
  if (strcmp(seen, line)) {
    report_notify("Tailscale for PS4 " TS_VERSION "\n%s", line);
    if ((fd = open(FW_SEEN_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) {
      write(fd, line, strlen(line));
      close(fd);
    }
  }
}

int
main(int argc, char **argv) {
  unsigned long mctx_off;
  unsigned long page_size;
  uint8_t *image;
  size_t image_size = 0;

  (void)argc;
  report_begin();
  report_log("launcher: PS4 stage 2, version " TS_VERSION ", uid %d", (int)getuid());
  report_firmware();

  if (leave_realtime_class()) {
    report_fail("launcher: could not lower the scheduling priority; not starting, "
                "because a busy daemon could then freeze the console");
    return 1;
  }

  mctx_off = probe_mcontext_offset();
  page_size = kernel_page_size();
  report_log("launcher: hw.pagesize %lu", page_size);

  if (!(image = read_go_image(&image_size))) {
    return 1;
  }

  static char *envp[] = {
      "HOME=/data/tailscale", "TMPDIR=/data/tailscale/tmp", "GOMAXPROCS=" GO_MAXPROCS,
      /* Soft limit: the GC works harder near it. The PS4's budget for a
       * background process is not known (UNVERIFIED). */
      "GOMEMLIMIT=192MiB", "PS4=1", 0,
  };
  static char *go_argv[] = {"tailscale", 0};

  (void)argv;
  return goload_run(image, image_size, go_argv, envp, page_size, mctx_off);
}
