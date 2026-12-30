/*
 * tinyinit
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
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_SERVICES    16
#define MAX_ARGS        32
#define RESTART_DELAY_S 2
#define DEFAULT_CONF    "/etc/tinyinit.conf"

typedef struct {
    char  *name;
    char **argv;
    size_t argc;
    pid_t  pid;
    int    restart;
    time_t next_start;
} service_t;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_reap = 0;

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

static void free_services(service_t *svcs, size_t n_svcs) {
    for (size_t i = 0; i < n_svcs; i++) {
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
        svcs[n].restart    = restart;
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

static int spawn_service(service_t *svc) {
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "tinyinit: fork(%s) failed: %s\n",
                svc->name, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        execvp(svc->argv[0], svc->argv);
        fprintf(stderr, "tinyinit: execvp(%s) failed: %s\n",
                svc->argv[0], strerror(errno));
        _exit(127);
    }

    svc->pid = pid;
    printf("tinyinit: started %s (pid=%ld)\n", svc->name, (long)pid);
    fflush(stdout);
    return 0;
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
            if (WIFEXITED(status)) {
                printf("tinyinit: %s (pid=%ld) exited with status %d\n",
                       svcs[idx].name, (long)pid, WEXITSTATUS(status));
            } else if (WIFSIGNALED(status)) {
                printf("tinyinit: %s (pid=%ld) killed by signal %d\n",
                       svcs[idx].name, (long)pid, WTERMSIG(status));
            }
            svcs[idx].pid = -1;
            if (!g_stop && svcs[idx].restart) {
                svcs[idx].next_start = time(NULL) + RESTART_DELAY_S;
            }
        } else {
            /* Adopted orphan process (important if running as PID 1) */
            printf("tinyinit: reaped orphan pid=%ld\n", (long)pid);
        }
        fflush(stdout);
    }
}

static void shutdown_services(service_t *svcs, size_t n_svcs) {
    printf("tinyinit: shutting down services...\n");
    fflush(stdout);

    for (size_t i = 0; i < n_svcs; i++) {
        if (svcs[i].pid > 0) {
            kill(svcs[i].pid, SIGTERM);
        }
    }

    /* Give children up to 3 seconds to exit cleanly before SIGKILL */
    for (int t = 0; t < 30; t++) {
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
            printf("tinyinit: sending SIGKILL to %s (pid=%ld)\n",
                   svcs[i].name, (long)svcs[i].pid);
            kill(svcs[i].pid, SIGKILL);
        }
    }
    reap_children(svcs, n_svcs);
}

int main(int argc, char *argv[]) {
    const char *conf_path = DEFAULT_CONF;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tinyinit: -c requires a config file path\n");
                return 1;
            }
            conf_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fprintf(stderr, "Usage: %s [-c <config_file>]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "tinyinit: unknown argument '%s'\n", argv[i]);
            fprintf(stderr, "Usage: %s [-c <config_file>]\n", argv[0]);
            return 1;
        }
    }

    if (install_signals() != 0) {
        perror("sigaction");
        return 1;
    }

    service_t services[MAX_SERVICES];
    memset(services, 0, sizeof(services));
    size_t n_services = 0;

    if (load_config(conf_path, services, &n_services) != 0) {
        return 1;
    }

    printf("tinyinit: starting supervisor (pid=%ld, config=%s, %zu services)\n",
           (long)getpid(), conf_path, n_services);
    fflush(stdout);

    for (size_t i = 0; i < n_services; i++) {
        spawn_service(&services[i]);
    }

    while (!g_stop) {
        if (g_reap) {
            g_reap = 0;
            reap_children(services, n_services);
        }

        time_t now = time(NULL);
        for (size_t i = 0; i < n_services; i++) {
            if (services[i].pid < 0 && services[i].restart &&
                now >= services[i].next_start) {
                spawn_service(&services[i]);
            }
        }

        struct timespec ts = { 0, 250000000L }; /* 250 ms tick */
        nanosleep(&ts, NULL);
    }

    shutdown_services(services, n_services);
    free_services(services, n_services);
    printf("tinyinit: shutdown complete\n");
    return 0;
}