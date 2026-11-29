#!/usr/bin/env bash
# Linux (Dell WSL) build of the PS4 payload (GoldHEN). Toolchain is pinned in
# tools/blazing-toolchain.txt; this script sets it up under $TC (default
# ../toolchain next to the checkout). The PS5 build (build-payload-linux.sh)
# and its outputs are not touched: everything here goes to out/ps4/ and the
# PS4 Go tree is a separate goroot-ps4.
#   tools/build-payload-ps4-linux.sh <version>      e.g. 0.7.1-blz1-ps4
#
# Outputs (out/ps4/):
#   tailscale-ps4.elf       stage 1 + stage 2 + Go program: send this one
#   tailscale-ps4-lite.elf  stage 1 + stage 2 only; needs the Go program that
#                           a run of tailscale-ps4.elf left on /data
#   tailscale-ps4.bin       flat-binary wrapper of tailscale-ps4.elf, for a
#                           GoldHEN whose loader only takes .bin
#   tailscale-go.bin        the Go program alone (what lands on /data)
set -euo pipefail
VERSION="${1:?version}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${TC:-$ROOT/../toolchain}"
SDK="$TC/ps4-payload-sdk"
export PS4_PAYLOAD_SDK="$SDK"  # orbis-ld reads it (its own script sets only PS5_PAYLOAD_SDK)
GOROOT_PS4="$TC/goroot-ps4"
GO_TGZ="$TC/go1.27.1.linux-amd64.tar.gz"
SDK_ZIP="$TC/ps4-payload-sdk-v0.9.zip"
PATCH="$ROOT/patches/go1.27.1-ps4.patch"

check() { echo "$2  $1" | sha256sum -c --quiet - || { echo "checksum mismatch: $1"; exit 1; }; }
check "$GO_TGZ"  63d339f0da5ab53635a56f2490a7984dfe12dfcff22ad749f63edaf590168445
check "$SDK_ZIP" 3190e88255a72161e5ce2f22a8ae8f638a2c5a9d1ff1e0209ed692d36b4d9ec5

[ -d "$SDK" ] || (cd "$TC" && unzip -q "$SDK_ZIP")

PATCH_SUM="$(sha256sum "$PATCH" | cut -d' ' -f1)"
if [ ! -x "$GOROOT_PS4/bin/go" ] || [ "$(cat "$GOROOT_PS4/.ps4-patched" 2>/dev/null)" != "$PATCH_SUM" ]; then
    rm -rf "$GOROOT_PS4" "$TC/go"
    tar -xzf "$GO_TGZ" -C "$TC" && mv "$TC/go" "$GOROOT_PS4"
    (cd "$GOROOT_PS4" && git apply -p1 "$PATCH" \
        && cp bin/go bin/go-bootstrap \
        && GOTOOLCHAIN=local GOROOT="$GOROOT_PS4" ./bin/go-bootstrap install cmd/go cmd/link \
        && echo "$PATCH_SUM" > .ps4-patched)
fi

OUT="$ROOT/out/ps4"; mkdir -p "$OUT" "$ROOT/.gotmp" "$ROOT/.gocache"
(cd "$ROOT/tsd" && GOROOT="$GOROOT_PS4" GOOS=freebsd GOARCH=amd64 CGO_ENABLED=0 GOTOOLCHAIN=local \
    GOTMPDIR="$ROOT/.gotmp" GOCACHE="$ROOT/.gocache-ps4" \
    "$GOROOT_PS4/bin/go" build -buildmode=pie -trimpath \
    -ldflags="-s -w -X main.version=$VERSION -X main.consoleModel=ps4" -o "$OUT/tailscale-go.bin" .)

CC="$SDK/bin/orbis-clang"
L="$ROOT/launcher-ps4"
CFLAGS=(-O2 -Wall -DTS_VERSION="\"$VERSION\"")

# Stage 2: runs in its own process, loads the Go program from /data.
"$CC" "${CFLAGS[@]}" -o "$OUT/stage2.elf" "$L/main.c" "$L/goload.c" "$L/report.c"

# Stage 1: runs in GoldHEN's process, writes the Go program, spawns stage 2.
STAGE1_SRC=("$L/stage1.c" "$L/report.c" "$L/elfldr/elfldr.c" "$L/elfldr/pt.c")
"$CC" "${CFLAGS[@]}" -I"$L" -DSTAGE2_ELF="\"$OUT/stage2.elf\"" -DGO_IMAGE="\"$OUT/tailscale-go.bin\"" \
    -o "$OUT/tailscale-ps4.elf" "${STAGE1_SRC[@]}"
"$CC" "${CFLAGS[@]}" -I"$L" -DSTAGE2_ELF="\"$OUT/stage2.elf\"" -DTS_LITE \
    -o "$OUT/tailscale-ps4-lite.elf" "${STAGE1_SRC[@]}"

# Flat binary for loaders that only take .bin (elfldr's bootstrap-bin).
"$CC" -O2 -fPIC -c -DPAYLOAD_ELF="\"$OUT/tailscale-ps4.elf\"" -o "$OUT/bootstrap-bin.o" "$L/bin/bootstrap-bin.c"
"$SDK/bin/orbis-ld" -T "$L/bin/bin_x86_64.x" -o "$OUT/tailscale-ps4.bin" "$OUT/bootstrap-bin.o"
"$SDK/bin/orbis-objcopy" -O binary --only-section=.text "$OUT/tailscale-ps4.bin"
rm -f "$OUT/bootstrap-bin.o"

ls -la "$OUT"
(cd "$OUT" && sha256sum tailscale-ps4.elf tailscale-ps4-lite.elf tailscale-ps4.bin tailscale-go.bin stage2.elf)
