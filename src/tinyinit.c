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
#define RESTART_DELAY_S 2

typedef struct {
    const char *name;
    char *const *argv;
    pid_t       pid;
    int         restart;
    time_t      next_start;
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

int main(void) {
    if (install_signals() != 0) {
        perror("sigaction");
        return 1;
    }

    /* Example supervised services */
    static char *const worker_a_argv[] = { "sh", "-c", "sleep 5; exit 0", NULL };
    static char *const worker_b_argv[] = { "sleep", "30", NULL };

    service_t services[MAX_SERVICES];
    size_t n_services = 0;

    services[n_services++] = (service_t){
        .name       = "worker-a",
        .argv       = worker_a_argv,
        .pid        = -1,
        .restart    = 1,
        .next_start = 0
    };
    services[n_services++] = (service_t){
        .name       = "worker-b",
        .argv       = worker_b_argv,
        .pid        = -1,
        .restart    = 1,
        .next_start = 0
    };

    printf("tinyinit: starting supervisor (pid=%ld, %zu services)\n",
           (long)getpid(), n_services);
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
    printf("tinyinit: shutdown complete\n");
    return 0;
}