# nullex

[![build](https://github.com/Giorgi-Apriashvili/nullex/actions/workflows/build.yml/badge.svg)](https://github.com/Giorgi-Apriashvili/nullex/actions/workflows/build.yml)

**Zero noise. Pure relay.**

A fast, parallelized, modern C++23 IRC client for Windows 11. Built for developers and power users who appreciate clean software and open protocols — no accounts, no subscriptions, no telemetry, just IRC.

## Architecture & Features

- **Parallel Windows IOCP Engine**: Native Winsock2 `ConnectEx` + I/O Completion Ports across dedicated I/O worker threads with lock-free SPSC ring buffers and batched MPSC event pipelines.
- **Native Windows 11 TLS 1.3 (Schannel)**: Zero external OpenSSL DLLs — uses Windows Schannel directly with OS certificate chain validation, optional SHA-256 certificate pinning, and client certificates (**SASL EXTERNAL / CertFP**).
- **Full IRCv3 Protocol Support**: `CAP LS 302`, `sasl` (`PLAIN` & `EXTERNAL`), `server-time`, `message-tags`, `echo-message`, `multi-prefix`, `away-notify`, `account-notify`, `extended-join`, `chghost`, `setname`, `batch`, `draft/chathistory`, `msgid`, `userhost-in-names`, `cap-notify`, `invite-notify`, `standard-replies`, and `utf8only`.
- **DPAPI Encrypted Credentials**: SASL and server passwords are protected at rest via Windows DPAPI (`CryptProtectData`), never stored in plaintext.
- **Async Plain-Text Logging & Parallel Search**: Off-thread batched readable `.log` files under `%APPDATA%\Nullex\logs` (with legacy `.jsonl` read support) and multi-threaded parallel log search (`Ctrl+F`).
- **Minimalist Obsidian & Mint UI**: Native Windows 11 dark titlebar (`DWMWA_CAPTION_COLOR`), single self-contained static executable (`nullex.exe`), mIRC formatting & hex colors, smart message grouping & compact mode, tab completion, command palette (`Ctrl+K`), system tray & native Windows 11 mention/DM notifications.
- **Verified Auto-Updates**: Checks GitHub Releases via WinHTTP, verifies downloads against `SHA256SUMS.txt` using Windows CNG SHA-256, and updates either the Inno Setup install or portable copy cleanly.

## Install

Download from the [Releases page](https://github.com/Giorgi-Apriashvili/nullex/releases):

- **`nullex-x.y.z-windows-x64-setup.exe`** — Per-user Windows 11 installer (no admin rights required). Installs to `%USERPROFILE%\programs\nullex`, adds Start Menu entry, optionally registers `irc://` and `ircs://` links, and preserves `%APPDATA%\Nullex` on uninstall.
- **`nullex-x.y.z-windows-x64.zip`** — Standalone portable build (`nullex.exe`).

Nullex requires Windows 11 (x64) and the Microsoft Edge WebView2 Runtime (preinstalled on Windows 11).

## Keyboard Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+K` | Open command palette (jump to channel, network, or action) |
| `Ctrl+F` | Parallel full-text log search |
| `Ctrl+N` | Add IRC network |
| `Ctrl+,` | Open Settings & About |
| `Ctrl+B` | Toggle network sidebar |
| `Ctrl+M` | Toggle members panel |
| `Alt+Up` / `Alt+Down` | Switch adjacent channels |
| `Tab` | Complete nick, `#channel`, or `/command` |
| `Up` / `Down` | Cycle per-buffer input history |

## Building from Source

Requirements: Visual Studio 2022/2026 (or Build Tools + Windows 11 SDK), LLVM `clang-cl` (optional), CMake 3.28+, Ninja.

```powershell
cmake --preset clang-cl-release
cmake --build --preset clang-cl-release
ctest --preset clang-cl-release --output-on-failure
```

To build the release packages (portable zip + Inno Setup installer if Inno Setup 6 is installed):

```powershell
cmake --build --preset msvc-release --target dist
```

## Releasing

Update `project(nullex VERSION X.Y.Z)` in `CMakeLists.txt`, commit, then tag and push:

```powershell
git tag v0.1.0
git push origin master --tags
```

GitHub Actions builds and tests both `msvc-release` and `clang-cl-release`, verifies the tag matches `CMakeLists.txt`, packages the portable zip, Inno Setup installer, and `SHA256SUMS.txt`, and publishes the GitHub Release automatically.

## License

MIT — see [LICENSE](LICENSE).
