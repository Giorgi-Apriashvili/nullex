# Nullex TODO

## High Priority

_(None currently)_

## Medium Priority

_(None currently)_

## Low Priority

- **Remote ZNC Disk Log Fetching (Deep Multi-Year Backlog Over Network)**
  - **Context**: Standard ZNC only replays its RAM playback buffer (`BufferSize`) over IRC and does not serve archived `log`-module daily files (`YYYY-MM-DD.log`, e.g. `/var/lib/znc/users/<user>/moddata/log/<net>/<#chan>/`) over the IRC protocol. Local ZNC daily `.log` reading, progressive pagination, and **Load entire backlog** are already implemented when files are available locally or via **Settings → IRC & Logs → Log Directory**.
  - **Future Options**:
    1. Built-in SSH/SFTP incremental log sync (e.g. syncing `user@host:/var/lib/znc/...` into Nullex's local log cache for full scrolling + instant parallel `Ctrl+F` search with no ZNC server changes).
    2. Optional `*backlog` (`znc-backlog`) IRC integration so clicking **Load 300 older** can query `/msg *backlog <channel> <count>` when that module is installed on a ZNC server.
- **Virtualized Message Feed Scroller**
  - Render only visible rows in `#messageFeed` when viewing tens of thousands of archived messages (e.g. 50,000+ rows) for constant-time 60fps scrolling.
