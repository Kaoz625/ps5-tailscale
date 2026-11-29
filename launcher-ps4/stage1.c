/* PS4 stage 1: the payload GoldHEN runs (PayLoader on port 9090, the
 * Payloader LaunchPad, or AutoRun).
 *
 * GoldHEN runs an ELF payload inside a process that already exists. The Go
 * runtime must not run there: it installs process-wide signal handlers and
 * treats a signal on a thread it does not know as fatal, so it would take
 * the host process down with it (the PS5 build avoids the same problem by
 * keeping system libraries out of its process). So this stage only:
 *
 *   1. raises its own privileges for a moment through GoldHEN's SDK call
 *      (syscall 500), or, if GoldHEN does not answer it, the SDK's kernel
 *      helpers; no firmware-specific kernel patch is applied;
 *   2. writes the embedded Go program to /data/tailscale/go-<version>.bin
 *      (skipped if the same file is already there; the "lite" build embeds
 *      no Go program and relies on that file);
 *   3. starts stage 2 (main.c) in a new process with elfldr_spawn(), which
 *      forks, executes the system's SceSpZeroConf eboot under ptrace, stops it
 *      at main() and loads stage 2 into it instead;
 *   4. puts its own credentials back and returns to GoldHEN.
 *
 * Step 3 follows ps4-payload-dev/elfldr v0.7 (GPL-3.0-or-later,
 * John Törnblom); the spawn code itself is vendored in elfldr/.
 *
 * Build with -DTS_VERSION="\"x.y.z\"" -DSTAGE2_ELF="\"path\"" and, unless
 * -DTS_LITE, -DGO_IMAGE="\"path\"". */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

#include <ps4/kernel.h>
#include <ps4/klog.h>

#include "elfldr/elfldr.h"
#include "fnv.h"
#include "report.h"

#ifndef TS_VERSION
#error "TS_VERSION must be defined"
#endif
#ifndef STAGE2_ELF
#error "STAGE2_ELF must name the stage 2 ELF to embed"
#endif

extern uint8_t stage2_elf[];
extern uint8_t stage2_elf_end[];
__asm__(".section .rodata\n"
        ".balign 0x4000\n"
        ".global stage2_elf\n"
        "stage2_elf:\n"
        ".incbin \"" STAGE2_ELF "\"\n"
        ".global stage2_elf_end\n"
        "stage2_elf_end:\n"
        ".text\n");

#ifndef TS_LITE
#ifndef GO_IMAGE
#error "GO_IMAGE must name the Go program to embed (or build with -DTS_LITE)"
#endif
extern const uint8_t go_image[];
extern const uint8_t go_image_end[];
__asm__(".section .rodata\n"
        ".balign 0x4000\n"
        ".global go_image\n"
        "go_image:\n"
        ".incbin \"" GO_IMAGE "\"\n"
        ".global go_image_end\n"
        "go_image_end:\n"
        ".text\n");
#endif

static void
say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void
say(const char *fmt, ...) {
  char line[512];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  klog_printf("tailscale-ps4: %s\n", line);
  report_log("%s", line);
}

#ifndef TS_LITE
static int
write_all(int fd, const uint8_t *p, size_t n) {
  while (n) {
    ssize_t w = write(fd, p, n > (1u << 20) ? (1u << 20) : n);
    if (w <= 0) {
      return -1;
    }
    p += w;
    n -= w;
  }
  return 0;
}

/* Leaves the embedded Go program in GO_IMAGE_PATH, with its sum next to it.
 * A file that is already there with the right sum is kept. */
static int
store_go_image(void) {
  const uint8_t *img = go_image;
  size_t size = (size_t)(go_image_end - go_image);
  char sum[40], have[40] = {0};
  int fd;

  snprintf(sum, sizeof(sum), "%016llx %zu", (unsigned long long)fnv64(img, size), size);
  if ((fd = open(GO_IMAGE_SUM, O_RDONLY)) >= 0) {
    read(fd, have, sizeof(have) - 1);
    close(fd);
    struct stat st;
    if (!strncmp(have, sum, strlen(sum)) && !stat(GO_IMAGE_PATH, &st) && (size_t)st.st_size == size) {
      say("stage 1: %s is current", GO_IMAGE_PATH);
      return 0;
    }
  }

  mkdir(GO_IMAGE_DIR, 0755);
  unlink(GO_IMAGE_SUM);
  if ((fd = open(GO_IMAGE_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) {
    say("stage 1: cannot create %s.tmp: %s", GO_IMAGE_PATH, strerror(errno));
    return -1;
  }
  if (write_all(fd, img, size) || fsync(fd)) {
    say("stage 1: writing %s.tmp: %s", GO_IMAGE_PATH, strerror(errno));
    close(fd);
    unlink(GO_IMAGE_PATH ".tmp");
    return -1;
  }
  close(fd);
  if (rename(GO_IMAGE_PATH ".tmp", GO_IMAGE_PATH)) {
    say("stage 1: rename to %s: %s", GO_IMAGE_PATH, strerror(errno));
    return -1;
  }
  if ((fd = open(GO_IMAGE_SUM, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) {
    write(fd, sum, strlen(sum));
    write(fd, "\n", 1);
    close(fd);
  }
  say("stage 1: wrote %s (%zu bytes, %s)", GO_IMAGE_PATH, size, sum);
  return 0;
}
#endif

/* GoldHEN's own SDK call (GoldHEN_Plugins_SDK: syscall 500, command 2 =
 * jailbreak, 3 = undo with the saved credentials). It is firmware-independent:
 * GoldHEN already knows its kernel. Layout from GoldHEN_Plugins_SDK
 * include/GoldHEN.h. */
#define GOLDHEN_SYSCALL 500
#define GOLDHEN_CMD_VERSION 0
#define GOLDHEN_CMD_JAILBREAK 2
#define GOLDHEN_CMD_UNJAILBREAK 3

struct goldhen_jailbreak_backup {
  uint32_t cr_uid;
  uint32_t cr_ruid;
  uint32_t cr_rgid;
  uint32_t cr_groups;
  uint64_t cr_paid;
  uint64_t cr_caps[2];
  void *cr_prison;
  void *fd_cdir;
  void *fd_jdir;
  void *fd_rdir;
};

static long
goldhen_cmd(long cmd, void *data) {
  /* 500 is renameat in the FreeBSD 9 table; GoldHEN takes the slot over.
   * The unused argument registers are zeroed, so that on a kernel without
   * GoldHEN the version probe is a renameat with null paths (EFAULT) and
   * the jailbreak command is never reached. */
  long n = GOLDHEN_SYSCALL;
  register long r10 __asm__("r10") = 0;
  unsigned char failed;
  __asm__ volatile("syscall; setc %1"
                   : "+a"(n), "=q"(failed), "+r"(r10)
                   : "D"(cmd), "S"(data), "d"(0L)
                   : "rcx", "r11", "r8", "r9", "memory");
  return failed ? -n : n;
}

int
main(void) {
  static const uint8_t allcaps[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  static char *const argv[] = {"tailscale", 0};
  unsigned int fw = kernel_get_fw_version();
  struct goldhen_jailbreak_backup jb;
  uint8_t caps[16];
  intptr_t prison = 0, rootdir = 0, jaildir = 0;
  int via_goldhen = 0;
  long ghver;
  int err = 0;
  pid_t pid = -1;

  klog_printf("tailscale-ps4: stage 1 " TS_VERSION ", firmware %x.%02x, pid %d\n", fw >> 24, (fw >> 16) & 0xff,
              (int)getpid());

  /* Privileges: GoldHEN's jailbreak call first. Only if GoldHEN does not
   * answer, the SDK's kernel helpers (which the SDK crt has already set up
   * for this firmware) do the same job. No kernel code is patched either way. */
  ghver = goldhen_cmd(GOLDHEN_CMD_VERSION, 0);
  memset(&jb, 0, sizeof(jb));
  if (ghver >= 0 && goldhen_cmd(GOLDHEN_CMD_JAILBREAK, &jb) >= 0) {
    via_goldhen = 1;
  } else if (kernel_get_ucred_caps(-1, caps) || !(prison = kernel_get_ucred_prison(-1)) ||
             !(rootdir = kernel_get_proc_rootdir(-1)) || !(jaildir = kernel_get_proc_jaildir(-1)) ||
             kernel_set_ucred_caps(-1, allcaps) || kernel_set_ucred_prison(-1, KERNEL_ADDRESS_PRISON0) ||
             kernel_set_proc_rootdir(-1, KERNEL_ADDRESS_ROOTVNODE) ||
             kernel_set_proc_jaildir(-1, KERNEL_ADDRESS_ROOTVNODE)) {
    klog_puts("tailscale-ps4: could not raise privileges (GoldHEN SDK call and SDK kernel helpers both failed)");
    err = -1;
  }

  if (!err) {
    report_begin();
    say("stage 1: version " TS_VERSION " in pid %d, privileges via %s (GoldHEN SDK answer %#lx)", (int)getpid(),
        via_goldhen ? "GoldHEN syscall 500" : "SDK kernel helpers", ghver);
#ifndef TS_LITE
    if (store_go_image()) {
      report_fail("could not write the Go program to %s (see the log)", GO_IMAGE_PATH);
      err = -1;
    }
#else
    if (access(GO_IMAGE_PATH, R_OK)) {
      report_fail("lite payload: %s is missing; send tailscale-ps4.elf once", GO_IMAGE_PATH);
      err = -1;
    }
#endif
  }

  if (!err) {
    /* elfldr's spawn needs ptrace on the new process. GoldHEN is expected to
     * allow that already (UNVERIFIED); nothing is patched here. */
    void (*old_chld)(int) = signal(SIGCHLD, SIG_IGN);
    pid = elfldr_spawn(-1, argv, stage2_elf, (size_t)(stage2_elf_end - stage2_elf));
    signal(SIGCHLD, old_chld);
    if (pid < 0) {
      report_fail("could not start the Tailscale process (elfldr_spawn failed; ptrace refused?), see klog");
      err = -1;
    } else {
      say("stage 1: Tailscale process started, pid %d", (int)pid);
    }
  }

  /* Back to the credentials GoldHEN's process had. */
  if (via_goldhen) {
    goldhen_cmd(GOLDHEN_CMD_UNJAILBREAK, &jb);
  } else if (prison) {
    kernel_set_ucred_caps(-1, caps);
    kernel_set_ucred_prison(-1, prison);
    kernel_set_proc_rootdir(-1, rootdir);
    kernel_set_proc_jaildir(-1, jaildir);
  }

  return err;
}
