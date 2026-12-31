/*
 * tinyinit - minimal zero-dependency C99 service supervisor and init daemon.
 * Copyright (C) k!M/pizslacker 2026
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_SERVICES        16
#define MAX_ARGS            32
#define LOG_BUF_SIZE        1024
#define DEFAULT_CONF        "/etc/tinyinit.conf"

#ifndef RESTART_DELAY_S
#define RESTART_DELAY_S     2
#endif

#ifndef MAX_RESTART_DELAY_S
#define MAX_RESTART_DELAY_S 60
#endif

#ifndef MAX_RESTARTS
#define MAX_RESTARTS        5
#endif

#ifndef STABLE_RUN_S
#define STABLE_RUN_S        30
#endif

typedef struct {
    char  *name;
    char **argv;
    size_t argc;
    pid_t  pid;
    int    log_fd;
    char   log_buf[LOG_BUF_SIZE];
    size_t log_len;
    int    restart;
    int    restarts;
    int    backoff_s;
    int    disabled;
    time_t started_at;
    time_t next_start;
} service_t;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_reap = 0;
static FILE *g_log_fp = NULL;

static void handle_signal(int sig) {
    if (sig == SIGCHLD) {
        g_reap = 1;
    } else if (sig == SIGTERM || sig == SIGINT) {
        g_stop = 1;
    }
}

static int install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    if (sigaction(SIGCHLD, &sa, NULL) != 0) return -1;
    if (sigaction(SIGTERM, &sa, NULL) != 0) return -1;
    if (sigaction(SIGINT,  &sa, NULL) != 0) return -1;
    return 0;
}

static void write_log_line(const char *tag, const char *line, size_t len) {
    FILE *out = g_log_fp ? g_log_fp : stdout;
    time_t now = time(NULL);
    struct tm tm_buf;
    char ts[32];

    if (localtime_r(&now, &tm_buf) != NULL) {
        strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm_buf);
    } else {
        snprintf(ts, sizeof(ts), "0000-00-00T00:00:00");
    }

    fprintf(out, "[%s] [%s] %.*s\n", ts, tag, (int)len, line);
    fflush(out);
}

static void close_log_fd(service_t *svc) {
    if (svc->log_len > 0) {
        write_log_line(svc->name, svc->log_buf, svc->log_len);
        svc->log_len = 0;
    }
    if (svc->log_fd >= 0) {
        close(svc->log_fd);
        svc->log_fd = -1;
    }
}

static void drain_service_log(service_t *svc) {
    if (svc->log_fd < 0) return;

    char chunk[512];
    for (;;) {
        ssize_t n = read(svc->log_fd, chunk, sizeof(chunk));
        if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
                char c = chunk[i];
                if (c == '\n') {
                    write_log_line(svc->name, svc->log_buf, svc->log_len);
                    svc->log_len = 0;
                } else if (c != '\r') {
                    if (svc->log_len >= LOG_BUF_SIZE - 1) {
                        write_log_line(svc->name, svc->log_buf, svc->log_len);
                        svc->log_len = 0;
                    }
                    svc->log_buf[svc->log_len++] = c;
                }
            }
        } else if (n == 0) {
            /* EOF: child closed stdout/stderr */
            close_log_fd(svc);
            return;
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            close_log_fd(svc);
            return;
        }
    }
}

static void free_services(service_t *svcs, size_t n_svcs) {
    for (size_t i = 0; i < n_svcs; i++) {
        close_log_fd(&svcs[i]);
        free(svcs[i].name);
        if (svcs[i].argv) {
            for (size_t j = 0; j < svcs[i].argc; j++) {
                free(svcs[i].argv[j]);
            }
            free(svcs[i].argv);
        }
    }
}

/* Split a line into whitespace-separated tokens, respecting 'single' and "double" quotes. */
static int tokenize_line(char *line, char *tokens[], int max_tokens) {
    int count = 0;
    char *p = line;

    while (*p != '\0') {
        while (isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#') break;

        if (count >= max_tokens) return -1;

        char *out = p;
        tokens[count++] = out;

        while (*p != '\0' && !isspace((unsigned char)*p)) {
            if (*p == '"' || *p == '\'') {
                char quote = *p++;
                while (*p != '\0' && *p != quote) {
                    *out++ = *p++;
                }
                if (*p != quote) return -1; /* unmatched quote */
                p++;
            } else {
                *out++ = *p++;
            }
        }

        if (*p != '\0') p++;
        *out = '\0';
    }
    return count;
}

static int parse_restart_policy(const char *s, int *out_restart) {
    if (strcmp(s, "always") == 0 || strcmp(s, "1") == 0 ||
        strcmp(s, "yes") == 0    || strcmp(s, "true") == 0) {
        *out_restart = 1;
        return 0;
    }
    if (strcmp(s, "no") == 0    || strcmp(s, "0") == 0 ||
        strcmp(s, "never") == 0 || strcmp(s, "false") == 0) {
        *out_restart = 0;
        return 0;
    }
    return -1;
}

static int load_config(const char *path, service_t *svcs, size_t *out_n) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        fprintf(stderr, "tinyinit: cannot open config '%s': %s\n",
                path, strerror(errno));
        return -1;
    }

    char line[1024];
    size_t n = 0;
    size_t lineno = 0;

    while (fgets(line, sizeof(line), fp) != NULL) {
        lineno++;

        char *tokens[MAX_ARGS + 2];
        int ntok = tokenize_line(line, tokens, MAX_ARGS + 2);
        if (ntok == 0) continue; /* blank line or comment */

        if (ntok < 3) {
            fprintf(stderr,
                    "tinyinit: %s:%zu: expected '<name> <restart> <command> [args...]'\n",
                    path, lineno);
            fclose(fp);
            free_services(svcs, n);
            return -1;
        }
        if (n >= MAX_SERVICES) {
            fprintf(stderr, "tinyinit: %s:%zu: too many services (max %d)\n",
                    path, lineno, MAX_SERVICES);
            fclose(fp);
            free_services(svcs, n);
            return -1;
        }

        int restart = 0;
        if (parse_restart_policy(tokens[1], &restart) != 0) {
            fprintf(stderr,
                    "tinyinit: %s:%zu: invalid restart policy '%s' (use always|no|0|1)\n",
                    path, lineno, tokens[1]);
            fclose(fp);
            free_services(svcs, n);
            return -1;
        }

        size_t argc = (size_t)(ntok - 2);
        char *name = strdup(tokens[0]);
        char **argv = calloc(argc + 1, sizeof(char *));
        if (!name || !argv) {
            free(name);
            free(argv);
            fclose(fp);
            free_services(svcs, n);
            return -1;
        }

        for (size_t i = 0; i < argc; i++) {
            argv[i] = strdup(tokens[i + 2]);
            if (!argv[i]) {
                for (size_t j = 0; j < i; j++) free(argv[j]);
                free(argv);
                free(name);
                fclose(fp);
                free_services(svcs, n);
                return -1;
            }
        }
        argv[argc] = NULL;

        svcs[n].name       = name;
        svcs[n].argv       = argv;
        svcs[n].argc       = argc;
        svcs[n].pid        = -1;
        svcs[n].log_fd     = -1;
        svcs[n].log_len    = 0;
        svcs[n].restart    = restart;
        svcs[n].restarts   = 0;
        svcs[n].backoff_s  = RESTART_DELAY_S;
        svcs[n].disabled   = 0;
        svcs[n].started_at = 0;
        svcs[n].next_start = 0;
        n++;
    }

    fclose(fp);
    if (n == 0) {
        fprintf(stderr, "tinyinit: no services defined in '%s'\n", path);
        return -1;
    }

    *out_n = n;
    return 0;
}

static int set_nonblock_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;

    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags < 0) return -1;
    if (fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0) return -1;
    return 0;
}

static int spawn_service(service_t *svc) {
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        fprintf(stderr, "tinyinit: pipe(%s) failed: %s\n",
                svc->name, strerror(errno));
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "tinyinit: fork(%s) failed: %s\n",
                svc->name, strerror(errno));
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        if (dup2(pipefd[1], STDOUT_FILENO) < 0 ||
            dup2(pipefd[1], STDERR_FILENO) < 0) {
            _exit(126);
        }
        close(pipefd[1]);
        execvp(svc->argv[0], svc->argv);
        fprintf(stderr, "execvp(%s) failed: %s\n",
                svc->argv[0], strerror(errno));
        _exit(127);
    }

    close(pipefd[1]);
    set_nonblock_cloexec(pipefd[0]);

    close_log_fd(svc);
    svc->log_fd     = pipefd[0];
    svc->log_len    = 0;
    svc->pid        = pid;
    svc->started_at = time(NULL);

    char msg[128];
    snprintf(msg, sizeof(msg), "started (pid=%ld)", (long)pid);
    write_log_line("tinyinit", msg, strlen(msg));
    return 0;
}

static void schedule_restart(service_t *svc, time_t now) {
    /* If it ran stably long enough, reset backoff and crash counter. */
    if (svc->started_at > 0 && (now - svc->started_at) >= STABLE_RUN_S) {
        svc->restarts  = 0;
        svc->backoff_s = RESTART_DELAY_S;
    }

    if (svc->restarts >= MAX_RESTARTS) {
        svc->disabled = 1;
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "%s reached max restarts (%d); disabling to prevent crash loop",
                 svc->name, MAX_RESTARTS);
        write_log_line("tinyinit", msg, strlen(msg));
        return;
    }

    int delay = svc->backoff_s;
    svc->restarts++;
    svc->next_start = now + delay;

    if (svc->backoff_s < MAX_RESTART_DELAY_S) {
        int next_backoff = svc->backoff_s * 2;
        svc->backoff_s = (next_backoff > MAX_RESTART_DELAY_S)
                         ? MAX_RESTART_DELAY_S
                         : next_backoff;
    }

    char msg[160];
    snprintf(msg, sizeof(msg), "scheduling restart %d/%d for %s in %ds",
             svc->restarts, MAX_RESTARTS, svc->name, delay);
    write_log_line("tinyinit", msg, strlen(msg));
}

static void reap_children(service_t *svcs, size_t n_svcs) {
    int status = 0;
    pid_t pid;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        size_t idx = n_svcs;
        for (size_t i = 0; i < n_svcs; i++) {
            if (svcs[i].pid == pid) {
                idx = i;
                break;
            }
        }

        if (idx < n_svcs) {
            /* Drain any final output written right before exit */
            drain_service_log(&svcs[idx]);
            close_log_fd(&svcs[idx]);

            char msg[160];
            if (WIFEXITED(status)) {
                snprintf(msg, sizeof(msg), "%s (pid=%ld) exited with status %d",
                         svcs[idx].name, (long)pid, WEXITSTATUS(status));
            } else if (WIFSIGNALED(status)) {
                snprintf(msg, sizeof(msg), "%s (pid=%ld) killed by signal %d",
                         svcs[idx].name, (long)pid, WTERMSIG(status));
            } else {
                snprintf(msg, sizeof(msg), "%s (pid=%ld) terminated",
                         svcs[idx].name, (long)pid);
            }
            write_log_line("tinyinit", msg, strlen(msg));

            svcs[idx].pid = -1;
            if (!g_stop && svcs[idx].restart && !svcs[idx].disabled) {
                schedule_restart(&svcs[idx], time(NULL));
            }
        } else {
            char msg[96];
            snprintf(msg, sizeof(msg), "reaped orphan pid=%ld", (long)pid);
            write_log_line("tinyinit", msg, strlen(msg));
        }
    }
}

static void shutdown_services(service_t *svcs, size_t n_svcs) {
    const char *start_msg = "shutting down services...";
    write_log_line("tinyinit", start_msg, strlen(start_msg));

    for (size_t i = 0; i < n_svcs; i++) {
        if (svcs[i].pid > 0) {
            kill(svcs[i].pid, SIGTERM);
        }
    }

    for (int t = 0; t < 30; t++) {
        for (size_t i = 0; i < n_svcs; i++) {
            drain_service_log(&svcs[i]);
        }
        reap_children(svcs, n_svcs);
        int alive = 0;
        for (size_t i = 0; i < n_svcs; i++) {
            if (svcs[i].pid > 0) alive++;
        }
        if (alive == 0) return;

        struct timespec ts = { 0, 100000000L }; /* 100 ms */
        nanosleep(&ts, NULL);
    }

    for (size_t i = 0; i < n_svcs; i++) {
        if (svcs[i].pid > 0) {
            char msg[128];
            snprintf(msg, sizeof(msg), "sending SIGKILL to %s (pid=%ld)",
                     svcs[i].name, (long)svcs[i].pid);
            write_log_line("tinyinit", msg, strlen(msg));
            kill(svcs[i].pid, SIGKILL);
        }
    }
    reap_children(svcs, n_svcs);
}

int main(int argc, char *argv[]) {
    const char *conf_path = DEFAULT_CONF;
    const char *log_path  = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tinyinit: -c requires a config file path\n");
                return 1;
            }
            conf_path = argv[++i];
        } else if (strcmp(argv[i], "-l") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tinyinit: -l requires a log file path\n");
                return 1;
            }
            log_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fprintf(stderr, "Usage: %s [-c <config_file>] [-l <log_file>]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "tinyinit: unknown argument '%s'\n", argv[i]);
            fprintf(stderr, "Usage: %s [-c <config_file>] [-l <log_file>]\n", argv[0]);
            return 1;
        }
    }

    if (log_path) {
        g_log_fp = fopen(log_path, "a");
        if (!g_log_fp) {
            fprintf(stderr, "tinyinit: cannot open log file '%s': %s\n",
                    log_path, strerror(errno));
            return 1;
        }
    }

    if (install_signals() != 0) {
        perror("sigaction");
        if (g_log_fp) fclose(g_log_fp);
        return 1;
    }

    service_t services[MAX_SERVICES];
    memset(services, 0, sizeof(services));
    size_t n_services = 0;

    if (load_config(conf_path, services, &n_services) != 0) {
        if (g_log_fp) fclose(g_log_fp);
        return 1;
    }

    char init_msg[256];
    snprintf(init_msg, sizeof(init_msg),
             "starting supervisor (pid=%ld, config=%s, %zu services)",
             (long)getpid(), conf_path, n_services);
    write_log_line("tinyinit", init_msg, strlen(init_msg));

    for (size_t i = 0; i < n_services; i++) {
        spawn_service(&services[i]);
    }

    struct pollfd pfds[MAX_SERVICES];
    size_t pfd_map[MAX_SERVICES];

    while (!g_stop) {
        nfds_t nfds = 0;
        for (size_t i = 0; i < n_services; i++) {
            if (services[i].log_fd >= 0) {
                pfds[nfds].fd      = services[i].log_fd;
                pfds[nfds].events  = POLLIN;
                pfds[nfds].revents = 0;
                pfd_map[nfds]      = i;
                nfds++;
            }
        }

        int rc = poll(pfds, nfds, 250); /* 250 ms max tick */
        if (rc > 0) {
            for (nfds_t k = 0; k < nfds; k++) {
                if (pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) {
                    drain_service_log(&services[pfd_map[k]]);
                }
            }
        }

        if (g_reap) {
            g_reap = 0;
            reap_children(services, n_services);
        }

        time_t now = time(NULL);
        for (size_t i = 0; i < n_services; i++) {
            if (services[i].pid < 0 && services[i].restart &&
                !services[i].disabled && now >= services[i].next_start) {
                spawn_service(&services[i]);
            }
        }
    }

    shutdown_services(services, n_services);
    free_services(services, n_services);

    const char *done_msg = "shutdown complete";
    write_log_line("tinyinit", done_msg, strlen(done_msg));
    if (g_log_fp) fclose(g_log_fp);
    return 0;
}
