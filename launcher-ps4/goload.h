#pragma once

#include <stddef.h>
#include <stdint.h>

/* Auxiliary vector entry that tells the patched Go runtime where the machine
 * context sits inside the ucontext a signal handler receives (see
 * patches/go1.27.1-ps4.patch). Not a FreeBSD tag; chosen to never collide. */
#define AT_PS4_MCTX_OFF 0x50533401ul

/* Map the Go PIE image held in memory, relocate it and jump into it on a
 * fresh stack. page_size goes to the program as AT_PAGESZ, mctx_off as
 * AT_PS4_MCTX_OFF. Only returns (with -1) if loading failed. */
int goload_run(const uint8_t *image, size_t size, char *const argv[], char *const envp[], unsigned long page_size,
               unsigned long mctx_off);
