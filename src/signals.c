#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file signals.c
 * @brief Obsługa sygnałów POSIX oparta na sigaction(), sigprocmask() i sigsuspend().
 *        Zastępuje przestarzałe signal() i eliminuje aktywne czekanie (busy waiting).
 */

#include "signals.h"
#include "common.h"

#include <errno.h>
#include <string.h>

/* Flagi modyfikowane w handlerze sygnału — wyłącznie typ volatile sig_atomic_t. */
static volatile sig_atomic_t g_stop_requested = 0;
static volatile sig_atomic_t g_last_stop_signal = 0;

/**
 * Bezpieczny async-signal-safe handler dla SIGINT/SIGTERM.
 * Zapisuje najpierw numer sygnału, dopiero potem ustawia flagę zatrzymania.
 */
static void handle_stop_signal(int signum) {
    g_last_stop_signal = signum;
    g_stop_requested = 1;
}

/**
 * Rejestruje funkcję obsługującą signum przez sigaction() z pustą maską.
 * Parametr restart != 0 włącza flagę SA_RESTART; restart == 0 pozwala
 * przerwać wywołania blokujące (np. waitpid/semop/msgrcv) kodem EINTR.
 */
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

/**
 * Instaluje obsługę SIGINT i SIGTERM bez SA_RESTART, aby procesy mogły
 * natychmiast zakończyć oczekiwanie na blokujących wywołaniach systemowych.
 */
int signals_install_shutdown_handlers(void) {
    if (signals_install_handler(SIGINT, handle_stop_signal, 0) == -1 ||
        signals_install_handler(SIGTERM, handle_stop_signal, 0) == -1) {
        return -1;
    }
    return 0;
}

/**
 * Ustawia ignorowanie (SIG_IGN) dla wskazanego sygnału przez sigaction().
 */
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

/** Zwraca 1, jeśli otrzymano SIGINT lub SIGTERM, w przeciwnym razie 0. */
int signals_stop_requested(void) {
    return g_stop_requested ? 1 : 0;
}

/** Zwraca numer ostatniego sygnału zatrzymania (lub 0, jeśli żaden nie nadszedł). */
int signals_last_stop_signal(void) {
    return (int)g_last_stop_signal;
}

/** Zeruje flagi zatrzymania (np. po fork() w procesie potomnym). */
void signals_clear_stop(void) {
    g_stop_requested = 0;
    g_last_stop_signal = 0;
}

/**
 * Atomowo usypia proces do chwili nadejścia SIGINT lub SIGTERM (bez busy waiting).
 * Wymaga wcześniejszego zainstalowania handlerów przez signals_install_shutdown_handlers().
 *
 * Pseudokod (zapobieganie utracie sygnału — lost wakeup):
 *   zablokuj SIGINT i SIGTERM (zapamiętaj poprzednią maskę old_set)
 *   wait_set := old_set \ {SIGINT, SIGTERM}
 *   dopóki !g_stop_requested:
 *       sigsuspend(wait_set)   // atomowo odblokowuje sygnały i usypia w jądrze
 *   przywróć maskę old_set
 */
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
