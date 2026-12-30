# tinyinit

A minimal, zero-dependency C99 service supervisor and `init` daemon for POSIX/Linux systems.

It parses supervised service definitions from `/etc/tinyinit.conf` (or `-c <config_file>`), spawns children via `fork`/`execvp`, reaps exited processes and adopted orphans asynchronously on `SIGCHLD`, applies exponential restart backoff with crash-loop protection, and performs a graceful `SIGTERM` → `SIGKILL` shutdown on exit.

## Usage:

```bash
./tinyinit [-c <config_file>] [-l <log_file>}
```
- `-c <config_file>`: Path to the service configuration file (defaults to `/etc/tinyinit.conf`).
- `-l <log_file>`: Append timestamped supervisor and service output to `<log_file>` (defaults to `stdout`).
- `-h, --help`: Print usage information and exit.

Press `Ctrl+C` (`SIGINT`) to trigger the graceful `SIGTERM` → wait → `SIGKILL` shutdown sequence.

### Example output:
```bash
$ ./tinyinit -c tinyinit.conf 
[2026-12-30T18:01:12] [tinyinit] starting supervisor (pid=2499042, config=tinyinit.conf, 3 services)
[2026-12-30T18:01:12] [tinyinit] started (pid=2499043)
[2026-12-30T18:01:12] [tinyinit] started (pid=2499044)
[2026-12-30T18:01:12] [tinyinit] started (pid=2499045)
[2026-12-30T18:01:12] [oneshot] boot complete
[2026-12-30T18:01:12] [tinyinit] oneshot (pid=2499045) exited with status 0
[2026-12-30T18:01:15] [tinyinit] worker-a (pid=2499043) exited with status 0
[2026-12-30T18:01:15] [tinyinit] scheduling restart 1/5 for worker-a in 2s
[2026-12-30T18:01:17] [tinyinit] started (pid=2499078)
[2026-12-30T18:01:20] [tinyinit] worker-a (pid=2499078) exited with status 0
[2026-12-30T18:01:20] [tinyinit] scheduling restart 2/5 for worker-a in 4s
[2026-12-30T18:01:24] [tinyinit] started (pid=2499125)
[2026-12-30T18:01:27] [tinyinit] worker-a (pid=2499125) exited with status 0
[2026-12-30T18:01:27] [tinyinit] scheduling restart 3/5 for worker-a in 8s
^C[2026-12-30T18:01:28] [tinyinit] shutting down services...
[2026-12-30T18:01:28] [tinyinit] worker-b (pid=2499044) killed by signal 2
[2026-12-30T18:01:28] [tinyinit] shutdown complete
```

### Configuration format
        > # <name> <restart> <command> [args...]
The following example excerpt is from the config-file `tinyinit.conf`:
```text
worker-a always sh -c "sleep 3; exit 0"
worker-b always sleep 30
oneshot  no     echo "boot complete"
```
- `name`: Short identifier used in timestamped log prefixes.
- `restart`: `always` (`1`, `yes`, `true`) to respawn on exit with exponential backoff, or `no` (`0`, `never`, `false`) to run once.
- `command [args...]`: Executable and arguments passed to `execvp`. Single (`'...'`) and double (`"..."`) quotes are supported for arguments with spaces.

### Logging

Each service's `stdout` and `stderr` are redirected into a per-service pipe (`O_NONBLOCK`, `FD_CLOEXEC`) polled by the supervisor event loop. Lines are flushed as:
```text
[2026-12-30T17:52:10] [tinyinit] starting supervisor (pid=1234, config=./tinyinit.conf, 2 services)
[2026-12-30T17:52:10] [oneshot] boot complete
```
Any trailing bytes buffered when a service exits or shuts down are flushed before closing the pipe.

### Supervision & Crash-Loop Protection

| Setting |	Default |	Behavior |
| :--- | :--- | :--- |
| MAX_SERVICES	| 16	| Maximum supervised services per config |
| MAX_ARGS	| 32	| Maximum arguments per service |
| LOG_BUF_SIZE |	1024	| Per-service line buffer size in bytes |
| RESTART_DELAY_S |	2s |	Initial restart delay on failure |
| MAX_RESTART_DELAY_S |	60s |	Cap for exponential backoff (2s → 4s → 8s → ...) |
| MAX_RESTARTS |	5 |	Disables service after consecutive crashes to prevent crash loops |
| STABLE_RUN_S |	30s |	Uptime required to reset the restart counter and backoff delay |

### Signal Handling
- **SIGCHLD**: Sets an async-signal-safe reap flag so the main loop drains final log output and collects exited children and adopted orphans with `waitpid(-1, &status, WNOHANG)` without leaving zombies.
- **SIGTERM / SIGINT**: Sends `SIGTERM` to all active services, drains their log pipes, waits up to 3 seconds (polling every 100 ms), and sends `SIGKILL` to any remaining processes before exiting cleanly.

## Project Structure

```text
tinyinit/
├── .github/
│   └── workflows/
│       └── main.yml       # GitHub Actions CI (GCC + Clang matrix, ASan/UBSan smoke test)
├── src/
│   └── tinyinit.c         # Config parser, signal handling, supervisor loop, backoff logic
├── tinyinit.1             # groff manual page
├── Makefile               # C99 release, debug (ASan/UBSan), install, uninstall, clean
├── LICENSE                # GPLv3 License
└── README.md              # Project overview and usage
```

### License

This project is open-source software licensed under the GNU General Public License v3.0 (GPLv3). See the [LICENSE](LICENSE) file for terms and conditions.

Copyright (C) k!M/pizslacker 2026
