# Tailscale app for PS4 (pkg)

A home-screen app (TITLE_ID BLZT00001, content IV0000-BLZT00001_00-TAILSCALEPS40000) that carries
`tailscale-ps4.elf` in `assets/misc/` and sends it to GoldHEN's payload loader on 127.0.0.1:9090,
then exits. Made because GoldHEN's payload menu did not list the .elf on Markus's PS4 (29 Nov 2026).

Build (Dell WSL Blazing, OpenOrbis v0.5.4): `MAINC=$(base64 -w0 main.c) bash build-on-dell-wsl.sh`.
PkgTool.Core needs DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 and libssl1.1 (Ubuntu focal deb) on Ubuntu 24.04.
Output 29 Nov: 27,656,192 B, sha256 1011b9b88f01f9af4f6ec43886e5ecd493e56ccb1a7bacafae265f9a305b0cb9.
The app logs to /data/tailscale-app.log (if the sandbox allows) and shows each step as a notification.
