#pragma once

#include <stddef.h>
#include <stdint.h>

/* 64-bit FNV-1a: a cheap check that the Go image on /data is the one stage 1
 * wrote (or that an FTP upload of it is complete). Not a security measure. */
static inline uint64_t
fnv64(const uint8_t *p, size_t n) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (size_t i = 0; i < n; i++) {
    h ^= p[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

/* Where the two stages meet: stage 1 writes the Go program here, stage 2
 * reads it. The version is part of the name so that two builds never mix. */
#define GO_IMAGE_DIR "/data/tailscale"
#define GO_IMAGE_PATH GO_IMAGE_DIR "/go-" TS_VERSION ".bin"
#define GO_IMAGE_SUM GO_IMAGE_PATH ".fnv"
