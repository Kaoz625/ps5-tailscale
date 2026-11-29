/* In-process loader for a Go program built for the PS4 (GOOS=freebsd,
 * -buildmode=pie, internal linking). PS4 version of launcher/goload.c.
 *
 * Differences from the PS5 loader:
 * - No kernel_mprotect: the process was set up by the embedded elfldr spawn
 *   code (stage 1), which gives it the jit capability bits, and a plain
 *   mprotect(PROT_READ|PROT_EXEC) on anonymous memory is what elfldr itself
 *   uses to load payloads. If that is refused, read+write+execute is tried.
 * - The page size handed to Go (AT_PAGESZ) is the kernel's own hw.pagesize.
 * - One extra auxv entry: AT_PS4_MCTX_OFF, the measured offset of the machine
 *   context in a signal ucontext (see main.c, probe_mcontext_offset). */

#include <elf.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/mman.h>

#include "goload.h"
#include "report.h"

/* Mapping granularity used by the loader. 16 KiB is the PS4/PS5 page size
 * and a multiple of any smaller one, so it is always safe. */
#define LOAD_ALIGN 0x4000ul
#define PAGE_TRUNC(x) ((x) & ~(LOAD_ALIGN - 1))
#define PAGE_ROUND(x) PAGE_TRUNC((x) + LOAD_ALIGN - 1)

#define GO_STACK_SIZE (1ul << 20)

#ifndef AT_PAGESZ
#define AT_PAGESZ 6
#endif
#ifndef AT_NULL
#define AT_NULL 0
#endif

void goload_enter(uintptr_t entry, uintptr_t *args, void *stack_top) __attribute__((noreturn));

/* Switch to the new stack and jump to the Go entry point. Never returns. */
__asm__(".intel_syntax noprefix\n"
        ".text\n"
        ".global goload_enter\n"
        ".type goload_enter, @function\n"
        "goload_enter:\n"
        "  mov rax, rdi\n"
        "  mov rdi, rsi\n"
        "  mov rsp, rdx\n"
        "  xor ebp, ebp\n"
        "  jmp rax\n"
        ".att_syntax prefix\n");

static int
image_check(const uint8_t *image, size_t size) {
  const Elf64_Ehdr *ehdr = (const Elf64_Ehdr *)image;

  if (size < sizeof(*ehdr) || memcmp(ehdr->e_ident, ELFMAG, SELFMAG)) {
    return -1;
  }
  if (ehdr->e_type != ET_DYN || ehdr->e_machine != EM_X86_64) {
    return -1;
  }
  if (ehdr->e_phoff + (size_t)ehdr->e_phnum * sizeof(Elf64_Phdr) > size) {
    return -1;
  }
  return 0;
}

int
goload_run(const uint8_t *image, size_t size, char *const argv[], char *const envp[], unsigned long page_size,
           unsigned long mctx_off) {
  const Elf64_Ehdr *ehdr = (const Elf64_Ehdr *)image;
  const Elf64_Phdr *phdr;
  const Elf64_Dyn *dyn = 0;
  const Elf64_Rela *rela = 0;
  size_t relasz = 0;
  uintptr_t min_vaddr = UINTPTR_MAX;
  uintptr_t max_vaddr = 0;
  uintptr_t bias;
  uint8_t *base;
  uint8_t *stack;
  uintptr_t *sp;
  int argc = 0;
  int envc = 0;

  if (image_check(image, size)) {
    report_fail("goload: the Go program is not a relocatable x86-64 ELF image");
    return -1;
  }
  phdr = (const Elf64_Phdr *)(image + ehdr->e_phoff);

  for (int i = 0; i < ehdr->e_phnum; i++) {
    if (phdr[i].p_type != PT_LOAD || !phdr[i].p_memsz) {
      continue;
    }
    if (phdr[i].p_offset + phdr[i].p_filesz > size) {
      report_fail("goload: the Go program is truncated");
      return -1;
    }
    if (phdr[i].p_vaddr < min_vaddr) {
      min_vaddr = phdr[i].p_vaddr;
    }
    if (phdr[i].p_vaddr + phdr[i].p_memsz > max_vaddr) {
      max_vaddr = phdr[i].p_vaddr + phdr[i].p_memsz;
    }
  }
  if (min_vaddr >= max_vaddr) {
    report_fail("goload: the Go program has no loadable segments");
    return -1;
  }
  min_vaddr = PAGE_TRUNC(min_vaddr);
  max_vaddr = PAGE_ROUND(max_vaddr);

  base = mmap(0, max_vaddr - min_vaddr, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) {
    report_fail("goload: no memory for the program (mmap %lu bytes: %s)", (unsigned long)(max_vaddr - min_vaddr),
                strerror(errno));
    return -1;
  }
  bias = (uintptr_t)base - min_vaddr;

  for (int i = 0; i < ehdr->e_phnum; i++) {
    if (phdr[i].p_type == PT_LOAD && phdr[i].p_filesz) {
      memcpy((void *)(bias + phdr[i].p_vaddr), image + phdr[i].p_offset, phdr[i].p_filesz);
    } else if (phdr[i].p_type == PT_DYNAMIC) {
      dyn = (const Elf64_Dyn *)(bias + phdr[i].p_vaddr);
    }
  }

  /* The Go linker only emits R_X86_64_RELATIVE for an internally linked PIE. */
  for (; dyn && dyn->d_tag != DT_NULL; dyn++) {
    if (dyn->d_tag == DT_RELA) {
      rela = (const Elf64_Rela *)(bias + dyn->d_un.d_ptr);
    } else if (dyn->d_tag == DT_RELASZ) {
      relasz = dyn->d_un.d_val;
    }
  }
  for (size_t i = 0; rela && i < relasz / sizeof(*rela); i++) {
    if (ELF64_R_TYPE(rela[i].r_info) != R_X86_64_RELATIVE) {
      report_fail("goload: unsupported relocation type %u", (unsigned)ELF64_R_TYPE(rela[i].r_info));
      return -1;
    }
    *(uintptr_t *)(bias + rela[i].r_offset) = bias + rela[i].r_addend;
  }

  /* Executable segments become R+X on whole 16 KiB pages; a page shared by
   * text and read-only data ends up executable, which is harmless. */
  for (int i = 0; i < ehdr->e_phnum; i++) {
    if (phdr[i].p_type != PT_LOAD || !(phdr[i].p_flags & PF_X)) {
      continue;
    }
    uintptr_t start = PAGE_TRUNC(bias + phdr[i].p_vaddr);
    uintptr_t end = PAGE_ROUND(bias + phdr[i].p_vaddr + phdr[i].p_memsz);
    if (mprotect((void *)start, end - start, PROT_READ | PROT_EXEC)) {
      int first = errno;
      if (mprotect((void *)start, end - start, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        report_fail("goload: could not make the program executable (mprotect R+X: %s, R+W+X: %s); "
                    "this jailbreak may not allow it",
                    strerror(first), strerror(errno));
        return -1;
      }
      report_log("goload: R+X refused (%s), text mapped R+W+X instead", strerror(first));
    }
  }

  stack = mmap(0, GO_STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (stack == MAP_FAILED) {
    report_fail("goload: no memory for the stack (mmap: %s)", strerror(errno));
    return -1;
  }

  while (argv && argv[argc]) {
    argc++;
  }
  while (envp && envp[envc]) {
    envc++;
  }

  /* argc, argv[], NULL, envp[], NULL, auxv pairs (3), AT_NULL */
  sp = (uintptr_t *)(stack + GO_STACK_SIZE);
  sp -= 1 + (argc + 1) + (envc + 1) + 6 + 2;
  sp = (uintptr_t *)((uintptr_t)sp & ~0xful);

  uintptr_t *p = sp;
  *p++ = (uintptr_t)argc;
  for (int i = 0; i < argc; i++) {
    *p++ = (uintptr_t)argv[i];
  }
  *p++ = 0;
  for (int i = 0; i < envc; i++) {
    *p++ = (uintptr_t)envp[i];
  }
  *p++ = 0;
  *p++ = AT_PAGESZ;
  *p++ = page_size;
  *p++ = AT_PS4_MCTX_OFF;
  *p++ = mctx_off;
  *p++ = AT_NULL;
  *p++ = 0;

  report_log("launcher: starting the Go program (image %p, %lu KiB, entry +%#lx)", base,
             (unsigned long)((max_vaddr - min_vaddr) >> 10), (unsigned long)ehdr->e_entry);
  fflush(stderr);
  /* If the Go runtime dies before the daemon has opened its own log, its
   * message lands in the launcher log. */
  report_capture_stderr();
  fflush(stdout);
  fflush(stderr);

  /* The file image has been copied and is not read again. */
  uintptr_t entry = bias + ehdr->e_entry;
  uintptr_t free_start = PAGE_ROUND((uintptr_t)image);
  uintptr_t free_end = PAGE_TRUNC((uintptr_t)image + size);
  if (free_end > free_start) {
    madvise((void *)free_start, free_end - free_start, MADV_FREE);
  }

  goload_enter(entry, sp, sp);
}
