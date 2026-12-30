# tinyinit

## Usage:

Press `Ctrl+C` (`SIGINT`) to trigger the graceful `SIGTERM` → wait → `SIGKILL` shutdown sequence.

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

### License

This project is open-source software licensed under the GNU General Public License v3.0 (GPLv3). See the [LICENSE](LICENSE) file for terms and conditions.

Copyright (C) k!M/pizslacker 2026
