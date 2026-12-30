#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file zawiadowca.c
 * @brief Proces zawiadowcy stacji (bin/zawiadowca): obsługa sygnałów SIGUSR1
 *        (wymuszony odjazd składu przy peronie) i SIGUSR2 (zamknięcie stacji)
 *        oraz opcjonalnego 1-sekundowego timera ITIMER_REAL dla opcji -f i -d.
 *
 * Oczekiwanie w pętli głównej odbywa się blokująco przez sigsuspend()
 * (brak aktywnego czekania i brak wyścigu utraty sygnału — lost wakeup).
 */

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "signals.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <unistd.h>

/** Parametry automatycznego sterowania sygnałami. */
typedef struct {
    int force_interval_sec; /**< 0 = wyłączony; >0 = auto-SIGUSR1 co N s */
    int close_delay_sec;    /**< 0 = wyłączony; >0 = auto-SIGUSR2 po N s */
} DispatcherOpts;

/* Flagi ustawiane wyłącznie w handlerach sygnałów (async-signal-safe). */
static volatile sig_atomic_t g_req_force_depart = 0;
static volatile sig_atomic_t g_req_close_station = 0;
static volatile sig_atomic_t g_alarm_tick = 0;

/** Handler SIGUSR1: zgłasza żądanie wymuszonego odjazdu. */
static void handle_force_depart_sig(int signum) {
    (void)signum;
    g_req_force_depart = 1;
}

/** Handler SIGUSR2: zgłasza żądanie zamknięcia stacji. */
static void handle_close_station_sig(int signum) {
    (void)signum;
    g_req_close_station = 1;
}

/** Handler SIGALRM: oznacza upływ kolejnej 1 s (tik dla opcji -f / -d). */
static void handle_alarm_tick(int signum) {
    (void)signum;
    g_alarm_tick = 1;
}

/** Uruchamia cykliczny timer ITIMER_REAL generujący SIGALRM co 1 sekundę. */
static void timer_start_periodic(void) {
    struct itimerval itv;
    itv.it_value.tv_sec = 1;
    itv.it_value.tv_usec = 0;
    itv.it_interval.tv_sec = 1;
    itv.it_interval.tv_usec = 0;

    if (setitimer(ITIMER_REAL, &itv, NULL) == -1) {
        metro_warn("setitimer(start zawiadowca)");
    }
}

/** Zatrzymuje timer ITIMER_REAL (wyzerowanie it_value i it_interval). */
static void timer_stop(void) {
    struct itimerval itv;
    itv.it_value.tv_sec = 0;
    itv.it_value.tv_usec = 0;
    itv.it_interval.tv_sec = 0;
    itv.it_interval.tv_usec = 0;

    if (setitimer(ITIMER_REAL, &itv, NULL) == -1) {
        metro_warn("setitimer(stop zawiadowca)");
    }
}

/** Wypisuje sposób użycia procesu zawiadowcy. */
static void print_usage(const char *prog) {
    printf("Użycie: %s [opcje]\n", (prog != NULL) ? prog : "./bin/zawiadowca");
    printf("  -f <0..%d>  interwał auto-SIGUSR1 w sekundach (0 = wyłączony)\n",
           METRO_MAX_TIME_SEC);
    printf("  -d <0..%d>  czas do auto-SIGUSR2 w sekundach (0 = wyłączony)\n",
           METRO_MAX_TIME_SEC);
    printf("  -h           wyświetla tę pomoc\n");
}

/** Parsuje argumenty -f, -d, -h. Zwraca: 0 = OK, 1 = pomoc (-h), -1 = błąd argumentów. */
static int parse_args(int argc, char *argv[], DispatcherOpts *opts) {
    opts->force_interval_sec = 0;
    opts->close_delay_sec = 0;

    opterr = 0;
    int opt;
    while ((opt = getopt(argc, argv, ":f:d:h")) != -1) {
        switch (opt) {
            case 'f':
                if (metro_parse_int(optarg, 0, METRO_MAX_TIME_SEC,
                                    &opts->force_interval_sec) == -1) {
                    metro_error_msg("Niepoprawna wartość -f '%s' [0..%d].",
                                    optarg, METRO_MAX_TIME_SEC);
                    return -1;
                }
                break;
            case 'd':
                if (metro_parse_int(optarg, 0, METRO_MAX_TIME_SEC,
                                    &opts->close_delay_sec) == -1) {
                    metro_error_msg("Niepoprawna wartość -d '%s' [0..%d].",
                                    optarg, METRO_MAX_TIME_SEC);
                    return -1;
                }
                break;
            case 'h':
                print_usage(argv[0]);
                return 1;
            case ':':
                metro_error_msg("Opcja -%c wymaga podania argumentu.", optopt);
                return -1;
            case '?':
            default:
                metro_error_msg("Nieznana opcja: -%c. Użyj -h.", optopt);
                return -1;
        }
    }

    if (optind < argc) {
        metro_error_msg("Nieoczekiwany argument: '%s'.", argv[optind]);
        return -1;
    }
    return 0;
}

/** Odczytuje spod SEM_SHM_MUTEX bieżący stan otwarcia stacji (1 = otwarta). */
static int is_station_open(const MetroIpc *ipc) {
    int open = 0;
    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        open = ipc->shm->station_open;
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }
    return open;
}

/**
 * Wymusza odjazd składu aktualnie przyjmującego pasażerów przy peronie (TRAIN_BOARDING)
 * przez bezpośrednie wysłanie kill(target_pid, SIGUSR1).
 *
 * Dla auto-SIGUSR1 (only_if_non_empty != 0) pomija pusty skład (0/P).
 * Ustawia flagę force_depart = 1 pod muteksem przed wysłaniem sygnału; w razie błędu
 * kill() cofa flagę do 0.
 */
static void dispatch_force_depart(const MetroIpc *ipc, MetroLogger *logger,
                                  int only_if_non_empty) {
    pid_t target_pid = -1;
    int target_id = -1;
    int on_board = 0;
    int cap_p = 0;
    int is_open = 0;
    MetroTrainState state = TRAIN_FINISHED;

    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
        if (errno != EIDRM && errno != EINVAL && errno != EINTR) {
            metro_warn("semop(lock SEM_SHM_MUTEX)");
        }
        return;
    }

    is_open = ipc->shm->station_open;
    target_id = ipc->shm->current_train_idx;
    cap_p = ipc->shm->cfg.train_capacity_p;

    if (is_open && target_id >= 0 && target_id < METRO_MAX_TRAINS) {
        state = ipc->shm->trains[target_id].state;
        if (state == TRAIN_BOARDING && ipc->shm->trains[target_id].pid > 0) {
            on_board = ipc->shm->passengers_on_board;
            if (!only_if_non_empty || on_board > 0) {
                target_pid = ipc->shm->trains[target_id].pid;
                ipc->shm->force_depart = 1;
            }
        }
    }

    if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    if (!is_open) {
        logger_log(logger, LOG_INFO,
                   "SIGUSR1 pominiety: stacja jest juz zamknieta.");
        return;
    }
    if (target_id < 0 || state != TRAIN_BOARDING) {
        logger_log(logger, LOG_WARN,
                   "SIGUSR1 pominiety: brak skladu przyjmujacego pasazerow na peronie.");
        return;
    }
    if (target_pid <= 0) {
        logger_log(logger, LOG_INFO,
                   "Auto-SIGUSR1 pominiety: sklad #%d stoi pusty (0/%d).",
                   target_id, cap_p);
        return;
    }

    errno = 0;
    if (kill(target_pid, METRO_SIG_FORCE_DEPART) == -1) {
        int saved_errno = errno;
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            ipc->shm->force_depart = 0;
            (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
        }
        if (saved_errno == ESRCH) {
            logger_log(logger, LOG_WARN,
                       "SIGUSR1: sklad #%d (pid=%ld) zdazyl sie zakonczyc.",
                       target_id, (long)target_pid);
        } else {
            errno = saved_errno;
            metro_warn("kill(SIGUSR1 maszynista)");
        }
        return;
    }

    logger_log(logger, LOG_SIGNAL,
               "SIGUSR1: wymuszono odjazd skladu #%d (pid=%ld, pasazerowie=%d/%d).",
               target_id, (long)target_pid, on_board, cap_p);
}

/**
 * Zamyka stację w pamięci dzielonej (station_open = 0, force_depart = 0),
 * zbiera PID-y niezakończonych składów pod SEM_SHM_MUTEX, a następnie
 * (już poza sekcją krytyczną) rozsyła do nich SIGUSR2.
 */
static void dispatch_close_station(const MetroIpc *ipc, MetroLogger *logger) {
    pid_t train_pids[METRO_MAX_TRAINS];
    int train_count = 0;
    int was_open = 0;
    int active_now = 0;

    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
        if (errno != EIDRM && errno != EINVAL && errno != EINTR) {
            metro_warn("semop(lock SEM_SHM_MUTEX)");
        }
        return;
    }

    was_open = ipc->shm->station_open;
    ipc->shm->station_open = 0;
    ipc->shm->force_depart = 0;

    int num_trains = ipc->shm->cfg.num_trains;
    if (num_trains > METRO_MAX_TRAINS) {
        num_trains = METRO_MAX_TRAINS;
    }
    for (int i = 0; i < num_trains; ++i) {
        if (ipc->shm->trains[i].pid > 0 &&
            ipc->shm->trains[i].state != TRAIN_FINISHED) {
            train_pids[train_count++] = ipc->shm->trains[i].pid;
        }
    }
    active_now = ipc->shm->trains_active;

    if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    if (was_open) {
        logger_log(logger, LOG_SIGNAL,
                   "SIGUSR2: zamknieto stacje (wysylam sygnal do %d skladow, trains_active=%d).",
                   train_count, active_now);
    } else {
        logger_log(logger, LOG_SIGNAL,
                   "SIGUSR2: stacja juz zamknieta (powiadamiam %d skladow).",
                   train_count);
    }

    for (int i = 0; i < train_count; ++i) {
        errno = 0;
        if (kill(train_pids[i], METRO_SIG_CLOSE_STATION) == -1 &&
            errno != ESRCH) {
            metro_warn("kill(SIGUSR2 maszynista)");
        }
    }
}

/**
 * Punkt wejścia procesu zawiadowcy.
 *
 * Pseudokod głównej pętli zdarzeń (sigsuspend):
 *   zainstaluj handlery (SIGINT, SIGTERM, SIGUSR1, SIGUSR2, SIGALRM) bez SA_RESTART
 *   dołącz do IPC i opublikuj pid_zawiadowca w StationShm
 *   zablokuj wymienione 5 sygnałów przez sigprocmask(SIG_BLOCK)
 *   jeśli -f > 0 lub -d > 0: uruchom timer 1-sekundowy ITIMER_REAL
 *   dopóki nie otrzymano SIGINT/SIGTERM:
 *       pobierz i wyzeruj flagi: do_close, do_force, do_tick
 *       jeśli wszystkie == 0:
 *           sigsuspend(wait_set)   // atomowe odblokowanie i sen w jądrze
 *           kontynuuj
 *       jeśli do_close (priorytet): zatrzymaj timer, dispatch_close_station(), kontynuuj
 *       jeśli do_force: dispatch_force_depart(only_if_non_empty = 0)
 *       jeśli do_tick i !close_sent:
 *           sprawdź station_open; zwiększ elapsed_sec
 *           jeśli upłynął close_delay_sec: zatrzymaj timer i dispatch_close_station()
 *           w przeciwnym razie jeśli elapsed_sec % force_interval_sec == 0:
 *               dispatch_force_depart(only_if_non_empty = 1)
 *   zatrzymaj timer (jeśli aktywny), przywróć maskę sygnałów, odłącz IPC
 */
int main(int argc, char *argv[]) {
    DispatcherOpts opts;
    int parse_rc = parse_args(argc, argv, &opts);
    if (parse_rc == 1) {
        return EXIT_SUCCESS;
    }
    if (parse_rc == -1) {
        return EXIT_FAILURE;
    }

    if (signals_install_shutdown_handlers() == -1 ||
        signals_install_handler(METRO_SIG_FORCE_DEPART,
                                handle_force_depart_sig, 0) == -1 ||
        signals_install_handler(METRO_SIG_CLOSE_STATION,
                                handle_close_station_sig, 0) == -1 ||
        signals_install_handler(SIGALRM, handle_alarm_tick, 0) == -1) {
        return EXIT_FAILURE;
    }

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_attach(&logger, ipc.sem_id, "ZAWIADOWCA", METRO_LOG_FILE, 1) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    /* Publikujemy PID dopiero po zainstalowaniu wszystkich handlerów sygnałów. */
    ipc.shm->pid_zawiadowca = getpid();

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    logger_log(&logger, LOG_INFO,
               "Zawiadowca gotowy (pid=%ld, auto_SIGUSR1=%ds, auto_SIGUSR2=%ds).",
               (long)getpid(), opts.force_interval_sec, opts.close_delay_sec);

    sigset_t block_set;
    sigset_t old_set;
    sigemptyset(&block_set);
    sigaddset(&block_set, SIGINT);
    sigaddset(&block_set, SIGTERM);
    sigaddset(&block_set, METRO_SIG_FORCE_DEPART);
    sigaddset(&block_set, METRO_SIG_CLOSE_STATION);
    sigaddset(&block_set, SIGALRM);

    errno = 0;
    if (sigprocmask(SIG_BLOCK, &block_set, &old_set) == -1) {
        metro_warn("sigprocmask(SIG_BLOCK zawiadowca)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    sigset_t wait_set = old_set;
    sigdelset(&wait_set, SIGINT);
    sigdelset(&wait_set, SIGTERM);
    sigdelset(&wait_set, METRO_SIG_FORCE_DEPART);
    sigdelset(&wait_set, METRO_SIG_CLOSE_STATION);
    sigdelset(&wait_set, SIGALRM);

    int timer_active = (opts.force_interval_sec > 0 || opts.close_delay_sec > 0);
    if (timer_active) {
        timer_start_periodic();
    }

    int elapsed_sec = 0;
    int close_sent = 0;

    while (!signals_stop_requested()) {
        int do_close = g_req_close_station;
        int do_force = g_req_force_depart;
        int do_tick = g_alarm_tick;

        g_req_close_station = 0;
        g_req_force_depart = 0;
        g_alarm_tick = 0;

        if (!do_close && !do_force && !do_tick) {
            sigsuspend(&wait_set);
            continue;
        }

        if (do_close) {
            close_sent = 1;
            if (timer_active) {
                timer_stop();
                timer_active = 0;
            }
            dispatch_close_station(&ipc, &logger);
            continue;
        }

        if (do_force) {
            dispatch_force_depart(&ipc, &logger, 0);
        }

        if (do_tick && !close_sent) {
            if (!is_station_open(&ipc)) {
                close_sent = 1;
                timer_stop();
                timer_active = 0;
                continue;
            }
            elapsed_sec++;
            if (opts.close_delay_sec > 0 &&
                elapsed_sec >= opts.close_delay_sec) {
                close_sent = 1;
                timer_stop();
                timer_active = 0;
                logger_log(&logger, LOG_SIGNAL,
                           "Uplynal czas %ds — automatyczne zamkniecie stacji.",
                           opts.close_delay_sec);
                dispatch_close_station(&ipc, &logger);
            } else if (opts.force_interval_sec > 0 &&
                       (elapsed_sec % opts.force_interval_sec) == 0) {
                dispatch_force_depart(&ipc, &logger, 1);
            }
        }
    }

    if (timer_active) {
        timer_stop();
    }

    errno = 0;
    if (sigprocmask(SIG_SETMASK, &old_set, NULL) == -1) {
        metro_warn("sigprocmask(SIG_SETMASK zawiadowca)");
    }

    logger_log(&logger, LOG_INFO, "Zawiadowca konczy prace (sygnal=%d).",
               signals_last_stop_signal());

    logger_close(&logger);
    ipc_detach_all(&ipc);
    return EXIT_SUCCESS;
}
