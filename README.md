# tinyinit

A minimal, zero-dependency C99 service supervisor and `init` daemon for POSIX/Linux systems.

It parses supervised service definitions from `/etc/tinyinit.conf` (or `-c <config_file>`), spawns children via `fork`/`execvp`, reaps exited processes and adopted orphans asynchronously on `SIGCHLD`, applies exponential restart backoff with crash-loop protection, and performs a graceful `SIGTERM` → `SIGKILL` shutdown on exit.

## Usage:

```bash
./tinyinit [-c <config_file>]
```

Press `Ctrl+C` (`SIGINT`) to trigger the graceful `SIGTERM` → wait → `SIGKILL` shutdown sequence.

### Configuration format
```text
# <name> <restart> <command> [args...]
worker-a always sh -c "sleep 3; exit 0"
worker-b always sleep 30
oneshot  no     echo "boot complete"
```
- Supports single (`'...'`) and double (`"..."`) quoted arguments with spaces.
- Accepts `always` / `1` / `yes` / `true` (restart on exit) or `no` / `0` / `never` / `false` (run once).


### Example output:
```bash
$ ./tinyinit 
tinyinit: starting supervisor (pid=2448361, 2 services)
tinyinit: started worker-a (pid=2448362)
tinyinit: started worker-b (pid=2448363)
tinyinit: worker-a (pid=2448362) exited with status 0
tinyinit: started worker-a (pid=2448406)
tinyinit: worker-a (pid=2448406) exited with status 0
tinyinit: started worker-a (pid=2448437)
tinyinit: worker-a (pid=2448437) exited with status 0
tinyinit: started worker-a (pid=2448477)
^Ctinyinit: shutting down services...
tinyinit: worker-a (pid=2448477) killed by signal 15
tinyinit: worker-b (pid=2448363) killed by signal 2
tinyinit: shutdown complete
```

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
