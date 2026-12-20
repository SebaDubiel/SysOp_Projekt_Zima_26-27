#ifndef SIGNALS_H
#define SIGNALS_H

#include <signal.h>

/**
 * Rejestruje handler sygnału przez sigaction().
 * restart != 0 ustawia SA_RESTART; 0 pozwala przerwać funkcje blokujące (EINTR).
 * Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int signals_install_handler(int signum, void (*handler)(int), int restart);

/**
 * Ustawia obsługę SIGINT oraz SIGTERM (bez SA_RESTART, by budzić waitpid/semop).
 * Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int signals_install_shutdown_handlers(void);

/** Ignoruje wskazany sygnał (SIG_IGN). Zwraca 0 lub -1 przy błędzie. */
int signals_ignore(int signum);

/** Zwraca 1, jeśli otrzymano sygnał zakończenia (SIGINT/SIGTERM), wpp. 0. */
int signals_stop_requested(void);

/** Zwraca numer ostatniego sygnału zakończenia (0, jeśli jeszcze nie wystąpił). */
int signals_last_stop_signal(void);

/** Zeruje flagę zakończenia (np. przed ponowną inicjalizacją). */
void signals_clear_stop(void);

/**
 * Blokuje proces bez busy waiting aż do nadejścia SIGINT lub SIGTERM.
 * Wykorzystuje sigprocmask() + sigsuspend() (brak wyścigu sygnałowego).
 */
void signals_wait_for_stop(void);

#endif /* SIGNALS_H */
