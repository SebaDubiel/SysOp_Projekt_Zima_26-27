#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "signals.h"
#include "common.h"

#include <errno.h>
#include <string.h>

static volatile sig_atomic_t g_stop_requested = 0;
static volatile sig_atomic_t g_last_stop_signal = 0;

static void handle_stop_signal(int signum) {
    g_last_stop_signal = signum;
    g_stop_requested = 1;
}

int signals_install_handler(int signum, void (*handler)(int), int restart) {
    if (handler == NULL) {
        metro_error_msg("signals_install_handler: przekazano NULL.");
        return -1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = restart ? SA_RESTART : 0;

    errno = 0;
    if (sigaction(signum, &sa, NULL) == -1) {
        metro_warn("sigaction");
        return -1;
    }
    return 0;
}

int signals_install_shutdown_handlers(void) {
    if (signals_install_handler(SIGINT, handle_stop_signal, 0) == -1 ||
        signals_install_handler(SIGTERM, handle_stop_signal, 0) == -1) {
        return -1;
    }
    return 0;
}

int signals_ignore(int signum) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);

    errno = 0;
    if (sigaction(signum, &sa, NULL) == -1) {
        metro_warn("sigaction(SIG_IGN)");
        return -1;
    }
    return 0;
}

int signals_stop_requested(void) {
    return g_stop_requested ? 1 : 0;
}

int signals_last_stop_signal(void) {
    return (int)g_last_stop_signal;
}

void signals_clear_stop(void) {
    g_stop_requested = 0;
    g_last_stop_signal = 0;
}

void signals_wait_for_stop(void) {
    sigset_t block_set;
    sigset_t old_set;

    sigemptyset(&block_set);
    sigaddset(&block_set, SIGINT);
    sigaddset(&block_set, SIGTERM);

    errno = 0;
    if (sigprocmask(SIG_BLOCK, &block_set, &old_set) == -1) {
        metro_warn("sigprocmask(SIG_BLOCK)");
        return;
    }

    sigset_t wait_set = old_set;
    sigdelset(&wait_set, SIGINT);
    sigdelset(&wait_set, SIGTERM);

    while (!g_stop_requested) {
        sigsuspend(&wait_set);
    }

    errno = 0;
    if (sigprocmask(SIG_SETMASK, &old_set, NULL) == -1) {
        metro_warn("sigprocmask(SIG_SETMASK)");
    }
}
