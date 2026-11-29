# PS4 build (GoldHEN)

Branch `ps4`, version `0.7.1-blz1-ps4`. **Not tested on a console yet.**
Everything this page says about the PS4 kernel that is marked UNVERIFIED is
a guess that the first run has to confirm or refute; the launcher log is
written so that it does.

## What is different from the PS5 build

| Part | PS5 | PS4 |
| --- | --- | --- |
| Loader | elfldr on 9021 spawns a new process | GoldHEN PayLoader (9090 / LaunchPad / AutoRun) runs the ELF **inside an existing system process** |
| Launcher | one stage (`launcher/`) | two stages (`launcher-ps4/`): `stage1.c` in GoldHEN's process, `main.c` in its own process |
| Privileges | ps5-payload-sdk kernel helpers | GoldHEN's SDK call (syscall 500, jailbreak / unjailbreak); SDK helpers only as fallback. No kernel patch. |
| Go program | embedded, mapped from memory | written to `/data/tailscale/go-<version>.bin` (+ `.fnv` checksum) by stage 1, read by stage 2 |
| ucontext pad | fixed 48 bytes in the Go patch | measured at start, passed to Go in auxv (`patches/go1.27.1-ps4.patch`) |
| GOMAXPROCS | 4 | 2 (plus `GOMEMLIMIT=192MiB`) |
| Hostname default | `ps5` | `ps4` |
| UDP relay default | 9295, 9296, 9297, 9302 | 9295, 9296, 9297, 987 (PS4 Remote Play) |
| Home screen icon | yes | no |
| Update check / install from the page | yes | off (releases are PS5 payloads) |

### Why two stages

GoldHEN runs an ELF payload in a process that already exists. The Go runtime
installs process-wide signal handlers and dies on a signal that arrives on a
thread it does not own, so running it there would put the host process at
risk. Stage 1 therefore only writes the Go program to `/data`, starts a new
process with the spawn code of ps4-payload-dev/elfldr v0.7 (fork, execute the
system's SceSpZeroConf eboot under ptrace, stop it at `main`, load stage 2
into it, give it root, prison0, the real root directory and elfldr's
capability set and authid), puts its own credentials back and returns.

Stage 2 (in the new process): logs the firmware, leaves the real-time
scheduling class (time-sharing at Sony's lowest priority 767, read back),
measures the ucontext layout, reads and checks the Go program, maps it and
jumps in, as `launcher/goload.c` does on the PS5.

## Files

- `out/ps4/tailscale-ps4.elf` - send this one.
- `out/ps4/tailscale-ps4-lite.elf` - 200 KB; starts the Go program a previous
  run of the full ELF left on `/data`. Good for AutoRun.
- `out/ps4/tailscale-ps4.bin` - the full ELF behind elfldr's flat-binary
  bootstrap, for a GoldHEN whose loader refuses ELF files.

## Logs

- `/data/tailscale/launcher.log` - both stages; the firmware line, the
  scheduling class before/after, the ucontext probe result, Go's last words.
- `/data/tailscale/tailscale.log` - the daemon, as on the PS5.
- klog (GoldHEN klog server, port 3232): stage 1's lines start `tailscale-ps4:`.

## UNVERIFIED assumptions about the PS4

1. GoldHEN's PayLoader runs ps4-payload-sdk v0.9 ELFs (third-party GoldHEN
   payloads built with that SDK say yes on 2.4b18.10+, firmware 9.00-12.52).
2. GoldHEN answers syscall 500 (GoldHEN_Plugins_SDK) with jailbreak/unjailbreak.
   If not, stage 1 falls back to the SDK's kernel helpers, which have offsets for
   listed firmwares up to 14.00 and a pattern search above.
3. ptrace of the spawned process is allowed under GoldHEN without patching the
   kernel (elfldr's own bootstrap patches the check; this build does not).
4. Sony's syscalls start at 532 as on the PS5 (the SDK's own numbers, 573, 591,
   594, agree), so the PS5 syscall emulation applies unchanged.
5. `kevent` 363 with the 32-byte struct, no `pipe2`, the `if_data` length
   field, 64 KiB `getdirentries` reads, `hw.ncpu`: all as on the PS5.
6. The machine context offset in a signal ucontext: measured; if the
   measurement fails the PS5 value (64) is used.
7. Scheduling classes and Sony's 256..767 priority range as on the PS5.
   Time-sharing at any priority is accepted; anything else refuses to start.
8. `/dev/notification0` takes the PS5's 0xC30-byte request (the libkernel
   request struct has the same layout on both consoles; the device path is the
   guess).
9. The PS4 Remote Play service answers clients that come from 127.0.0.1, and
   uses UDP 9295-9297 and 987.
10. Memory: the budget of a SceSpZeroConf-hosted process is enough for the
    daemon (about 25 MB of program plus Go's heap).
11. `sendfile`, errno 163 on network changes, rest mode: the PS5 handling is
    kept; whether the PS4 behaves the same is not known.
