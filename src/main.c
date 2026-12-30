#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file main.c
 * @brief Proces główny symulacji (bin/metro): parsowanie i walidacja CLI,
 *        inicjalizacja IPC (w tym trains_active przed fork()), uruchamianie
 *        procesów potomnych oraz koordynacja zamykania po rolach i sprzątania.
 */

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "signals.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/** Role procesów potomnych zarządzanych przez bin/metro. */
typedef enum {
    ROLE_UNKNOWN = 0,
    ROLE_ZAWIADOWCA,
    ROLE_KASA,
    ROLE_PASAZER,
    ROLE_MASZYNISTA
} ChildRole;

/** Opcje uruchomieniowe przekazywane do sterowania i trybu testowego. */
typedef struct {
    int force_depart_sec;
    int close_after_sec;
    int no_passengers;
} MetroRunOptions;

/** Rejestr PID-ów uruchomionych procesów potomnych (-1 = brak / zakończony). */
typedef struct {
    pid_t zawiadowca;
    pid_t kasa;
    pid_t pasazer;
    pid_t maszynisci[METRO_MAX_TRAINS];
    int maszynisci_count;
} ChildPids;

/** Zeruje rejestr PID-ów wszystkich potomków do wartości -1. */
static void children_reset(ChildPids *children) {
    children->zawiadowca = -1;
    children->kasa = -1;
    children->pasazer = -1;
    children->maszynisci_count = 0;
    for (int i = 0; i < METRO_MAX_TRAINS; ++i) {
        children->maszynisci[i] = -1;
    }
}

/** Zlicza nadal działające procesy maszynistów. */
static int maszynisci_active_count(const ChildPids *children) {
    int count = 0;
    for (int i = 0; i < children->maszynisci_count; ++i) {
        if (children->maszynisci[i] > 0) {
            count++;
        }
    }
    return count;
}

/** Zlicza wszystkie nadal aktywne procesy potomne (maszyniści + pozostałe role). */
static int children_active_count(const ChildPids *children) {
    int count = maszynisci_active_count(children);
    if (children->zawiadowca > 0) {
        count++;
    }
    if (children->kasa > 0) {
        count++;
    }
    if (children->pasazer > 0) {
        count++;
    }
    return count;
}

/** Wysyła SIGTERM do procesu potomnego, jeśli PID > 0; ignoruje ESRCH. */
static void kill_child_if_alive(pid_t pid) {
    if (pid <= 0) {
        return;
    }
    errno = 0;
    if (kill(pid, SIGTERM) == -1 && errno != ESRCH) {
        metro_warn("kill(SIGTERM)");
    }
}

/** Wysyła SIGTERM do wszystkich zarejestrowanych, aktywnych procesów potomnych. */
static void terminate_children(const ChildPids *children) {
    kill_child_if_alive(children->pasazer);
    kill_child_if_alive(children->zawiadowca);
    kill_child_if_alive(children->kasa);
    for (int i = 0; i < children->maszynisci_count; ++i) {
        kill_child_if_alive(children->maszynisci[i]);
    }
}

/**
 * Usuwa PID z rejestru po jego odebraniu w waitpid(), zapisuje etykietę do logu
 * i zwraca odpowiadającą rolę procesu.
 */
static ChildRole clear_child_pid(ChildPids *children, pid_t pid,
                                 char *label, size_t label_size) {
    if (children->zawiadowca == pid) {
        children->zawiadowca = -1;
        snprintf(label, label_size, "ZAWIADOWCA");
        return ROLE_ZAWIADOWCA;
    }
    if (children->kasa == pid) {
        children->kasa = -1;
        snprintf(label, label_size, "KASA");
        return ROLE_KASA;
    }
    if (children->pasazer == pid) {
        children->pasazer = -1;
        snprintf(label, label_size, "GENERATOR");
        return ROLE_PASAZER;
    }
    for (int i = 0; i < children->maszynisci_count; ++i) {
        if (children->maszynisci[i] == pid) {
            children->maszynisci[i] = -1;
            snprintf(label, label_size, "MASZYNISTA #%d", i);
            return ROLE_MASZYNISTA;
        }
    }
    snprintf(label, label_size, "NIEZNANY");
    return ROLE_UNKNOWN;
}

/**
 * Buduje ścieżkę do programu potomnego w tym samym katalogu co argv[0]
 * (lub w katalogu "bin/", gdy argv[0] nie zawiera separatora '/').
 */
static int build_bin_path(const char *argv0, const char *name,
                          char *out, size_t out_size) {
    const char *slash = (argv0 != NULL) ? strrchr(argv0, '/') : NULL;
    int n;

    if (slash != NULL) {
        ptrdiff_t diff = slash - argv0;
        if (diff < 0 || diff > INT_MAX) {
            return -1;
        }
        int dir_len = (int)diff;
        if (dir_len == 0) {
            n = snprintf(out, out_size, "/%s", name);
        } else {
            n = snprintf(out, out_size, "%.*s/%s", dir_len, argv0, name);
        }
    } else {
        n = snprintf(out, out_size, "bin/%s", name);
    }

    return (n >= 0 && (size_t)n < out_size) ? 0 : -1;
}

/**
 * Uruchamia proces potomny przez fork() + execv().
 * Przed fork() opróżnia bufory stdio (fflush(NULL)), aby uniknąć duplikacji wyjścia.
 * Przy błędzie execv() potomek kończy się przez _exit(127) bez opróżniania buforów rodzica.
 */
static pid_t spawn_child(const char *bin_path, char *const argv[],
                         MetroLogger *logger, const char *label) {
    fflush(NULL);

    errno = 0;
    pid_t pid = fork();
    if (pid == -1) {
        metro_warn("fork");
        logger_log(logger, LOG_ERROR,
                   "Nie udalo sie uruchomic %s (fork).", label);
        return -1;
    }

    if (pid == 0) {
        execv(bin_path, argv);
        metro_warn("execv");
        _exit(127);
    }

    logger_log(logger, LOG_INFO, "Uruchomiono proces %s (pid=%ld).",
               label, (long)pid);
    return pid;
}

/** Ustawia simulation_running = 0 w pamięci dzielonej pod SEM_SHM_MUTEX. */
static void mark_simulation_stopped(MetroIpc *ipc) {
    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        ipc->shm->simulation_running = 0;
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }
}

/** Odczytuje bezpiecznie spod SEM_SHM_MUTEX, czy stacja została już zamknięta. */
static int is_station_closed(MetroIpc *ipc) {
    int closed = 0;
    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        closed = !ipc->shm->station_open;
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }
    return closed;
}

/**
 * Inicjuje łagodne zamknięcie stacji po zakończeniu generatora pasażerów:
 * ustawia station_open = 0 w SHM i wysyła SIGUSR2 do zawiadowcy.
 * Jeśli zawiadowca nie zdążył opublikować PID lub już wyszedł (ESRCH),
 * przekazuje SIGUSR2 bezpośrednio do aktywnych maszynistów.
 */
static void trigger_graceful_close(const ChildPids *children, MetroIpc *ipc,
                                   MetroLogger *logger) {
    pid_t zaw_pid = -1;
    pid_t train_pids[METRO_MAX_TRAINS];
    int train_count = 0;
    int was_open = 0;

    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        was_open = ipc->shm->station_open;
        ipc->shm->station_open = 0;
        zaw_pid = ipc->shm->pid_zawiadowca;
        int n = ipc->shm->cfg.num_trains;
        if (n > METRO_MAX_TRAINS) {
            n = METRO_MAX_TRAINS;
        }
        for (int i = 0; i < n; ++i) {
            if (ipc->shm->trains[i].pid > 0 &&
                ipc->shm->trains[i].state != TRAIN_FINISHED) {
                train_pids[train_count++] = ipc->shm->trains[i].pid;
            }
        }
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }

    if (was_open) {
        logger_log(logger, LOG_SIGNAL,
                   "Zamykanie stacji po zakonczeniu naplywu pasazerow (czekam na powrot skladow).");
    }

    if (children->zawiadowca > 0 && zaw_pid > 0) {
        errno = 0;
        if (kill(zaw_pid, METRO_SIG_CLOSE_STATION) == 0) {
            return;
        }
        if (errno != ESRCH) {
            metro_warn("kill(SIGUSR2 zawiadowca)");
        }
    }

    /* Fallback, gdy zawiadowca nie zdążył się zarejestrować lub już wyszedł. */
    for (int i = 0; i < train_count; ++i) {
        errno = 0;
        if (kill(train_pids[i], METRO_SIG_CLOSE_STATION) == -1 &&
            errno != ESRCH) {
            metro_warn("kill(SIGUSR2 maszynista)");
        }
    }
}

/**
 * Zbiera wszystkie procesy potomne i koordynuje zamykanie po rolach.
 * Zwraca 1, jeśli wystąpiło nieoczekiwane zakończenie lub błąd waitpid(), inaczej 0.
 *
 * Pseudokod:
 *   dopóki istnieją aktywne procesy potomne:
 *       jeśli !stop_sent i nadszedł SIGINT/SIGTERM:
 *           stop_sent := 1; zatrzymaj symulację i wyślij SIGTERM wszystkim potomkom
 *       pid := waitpid(-1, &status, 0)   // przy EINTR kontynuuj, przy ECHILD wyjdź
 *       role := usuń pid z rejestru i zaloguj kod/sygnał wyjścia
 *       jeśli stop_sent: kontynuuj zbieranie
 *       jeśli role == GENERATOR i kod == 0:
 *           zamknij stację łagodnie (SIGUSR2 -> zawiadowca / fallback -> składy)
 *       w przeciwnym razie jeśli role == MASZYNISTA i kod == 0 i stacja zamknięta:
 *           kontynuuj oczekiwanie na pozostałe składy
 *       w przeciwnym razie (awaria lub przedwczesne wyjście):
 *           stop_sent := 1; had_unexpected_error := 1; wyślij SIGTERM pozostałym
 *       jeśli generator zakończony i brak aktywnych maszynistów:
 *           stop_sent := 1; wyślij SIGTERM do kasy i zawiadowcy
 */
static int reap_all_children(ChildPids *children, MetroIpc *ipc,
                             MetroLogger *logger, int initial_stop_sent) {
    int stop_sent = initial_stop_sent;
    int close_sent = 0;
    int had_unexpected_error = 0;

    while (children_active_count(children) > 0) {
        if (!stop_sent && signals_stop_requested()) {
            stop_sent = 1;
            logger_log(logger, LOG_SIGNAL,
                       "Otrzymano sygnal=%d; wysylam SIGTERM do procesow potomnych.",
                       signals_last_stop_signal());
            mark_simulation_stopped(ipc);
            terminate_children(children);
        }

        int status = 0;
        errno = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid == -1) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == ECHILD) {
                break;
            }
            metro_warn("waitpid");
            had_unexpected_error = 1;
            break;
        }

        char label[32];
        ChildRole role = clear_child_pid(children, pid, label, sizeof(label));

        int clean_zero_exit = (WIFEXITED(status) && WEXITSTATUS(status) == 0);
        if (WIFEXITED(status)) {
            logger_log(logger, clean_zero_exit ? LOG_INFO : LOG_WARN,
                       "Proces %s (pid=%ld) zakonczyl sie kodem %d.",
                       label, (long)pid, WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            logger_log(logger, stop_sent ? LOG_INFO : LOG_WARN,
                       "Proces %s (pid=%ld) przerwany sygnalem %d.",
                       label, (long)pid, WTERMSIG(status));
        }

        if (stop_sent) {
            continue;
        }

        if (role == ROLE_PASAZER && clean_zero_exit) {
            if (!close_sent) {
                close_sent = 1;
                trigger_graceful_close(children, ipc, logger);
            }
        } else if (role == ROLE_MASZYNISTA && clean_zero_exit &&
                   (close_sent || is_station_closed(ipc))) {
            close_sent = 1;
        } else {
            stop_sent = 1;
            had_unexpected_error = 1;
            logger_log(logger, LOG_WARN,
                       "Nieoczekiwane zakonczenie procesu %s; zatrzymuje pozostale.",
                       label);
            mark_simulation_stopped(ipc);
            terminate_children(children);
            continue;
        }

        if (!stop_sent && children->pasazer <= 0 &&
            maszynisci_active_count(children) == 0) {
            stop_sent = 1;
            logger_log(logger, LOG_INFO,
                       "Wszystkie sklady zakonczyly kursy; zamykam kase i zawiadowce.");
            mark_simulation_stopped(ipc);
            terminate_children(children);
        }
    }

    return had_unexpected_error;
}

/**
 * Parsuje opcje CLI za pomocą getopt() ze ścisłą walidacją liczb całkowitych.
 * Zakres zależny (R <= P) weryfikowany jest później w metro_validate_config(),
 * dzięki czemu kolejność flag -r i -p nie ma znaczenia.
 * Zwraca: 0 = OK, 1 = wyświetlono pomoc (-h), -1 = błąd argumentów.
 */
static int parse_cli_args(int argc, char *argv[], SimConfig *cfg,
                          MetroRunOptions *run_opts) {
    run_opts->force_depart_sec = 0;
    run_opts->close_after_sec = 0;
    run_opts->no_passengers = 0;

    opterr = 0;
    int opt;

    while ((opt = getopt(argc, argv, ":n:p:r:t:m:c:b:v:f:d:xh")) != -1) {
        switch (opt) {
            case 'n':
                if (metro_parse_int(optarg, 1, METRO_MAX_TRAINS, &cfg->num_trains) == -1) {
                    metro_error_msg("Niepoprawna wartość -n '%s' [1..%d].",
                                    optarg, METRO_MAX_TRAINS);
                    return -1;
                }
                break;
            case 'p':
                if (metro_parse_int(optarg, 1, METRO_MAX_CAPACITY_P, &cfg->train_capacity_p) == -1) {
                    metro_error_msg("Niepoprawna wartość -p '%s' [1..%d].",
                                    optarg, METRO_MAX_CAPACITY_P);
                    return -1;
                }
                break;
            case 'r':
                if (metro_parse_int(optarg, 0, METRO_MAX_CAPACITY_P, &cfg->bike_capacity_r) == -1) {
                    metro_error_msg("Niepoprawna wartość -r '%s' [0..P].", optarg);
                    return -1;
                }
                break;
            case 't':
                if (metro_parse_int(optarg, 1, METRO_MAX_TIME_SEC, &cfg->depart_interval_sec) == -1) {
                    metro_error_msg("Niepoprawna wartość -t '%s' [1..%d].",
                                    optarg, METRO_MAX_TIME_SEC);
                    return -1;
                }
                break;
            case 'm':
                if (metro_parse_int(optarg, 1, METRO_MAX_PASSENGERS, &cfg->total_passengers) == -1) {
                    metro_error_msg("Niepoprawna wartość -m '%s' [1..%d].",
                                    optarg, METRO_MAX_PASSENGERS);
                    return -1;
                }
                break;
            case 'c':
                if (metro_parse_int(optarg, 1, METRO_MAX_CONCURRENT, &cfg->max_concurrent_proc) == -1) {
                    metro_error_msg("Niepoprawna wartość -c '%s' [1..%d].",
                                    optarg, METRO_MAX_CONCURRENT);
                    return -1;
                }
                break;
            case 'b':
                if (metro_parse_int(optarg, 0, 100, &cfg->bike_percent) == -1) {
                    metro_error_msg("Niepoprawna wartość -b '%s' [0..100].", optarg);
                    return -1;
                }
                break;
            case 'v':
                if (metro_parse_int(optarg, 0, 1000, &cfg->vip_permille) == -1) {
                    metro_error_msg("Niepoprawna wartość -v '%s' [0..1000].", optarg);
                    return -1;
                }
                break;
            case 'f':
                if (metro_parse_int(optarg, 0, METRO_MAX_TIME_SEC,
                                    &run_opts->force_depart_sec) == -1) {
                    metro_error_msg("Niepoprawna wartość -f '%s' [0..%d].",
                                    optarg, METRO_MAX_TIME_SEC);
                    return -1;
                }
                break;
            case 'd':
                if (metro_parse_int(optarg, 0, METRO_MAX_TIME_SEC,
                                    &run_opts->close_after_sec) == -1) {
                    metro_error_msg("Niepoprawna wartość -d '%s' [0..%d].",
                                    optarg, METRO_MAX_TIME_SEC);
                    return -1;
                }
                break;
            case 'x':
                run_opts->no_passengers = 1;
                break;
            case 'h':
                metro_print_usage(argv[0]);
                return 1;
            case ':':
                metro_error_msg("Opcja -%c wymaga podania argumentu.", optopt);
                return -1;
            case '?':
            default:
                metro_error_msg("Nieznana opcja: -%c. Użyj -h, aby zobaczyć pomoc.", optopt);
                return -1;
        }
    }

    if (optind < argc) {
        metro_error_msg("Nieoczekiwany argument pozycyjny: '%s'.", argv[optind]);
        return -1;
    }

    return 0;
}

/**
 * Punkt wejścia procesu nadzorującego symulację (bin/metro):
 * 1. Parsuje i waliduje parametry CLI oraz instaluje handlery SIGINT/SIGTERM.
 * 2. Tworzy zasoby IPC (prawa METRO_IPC_PERMS) i inicjuje StationShm;
 *    ustawia trains_active = cfg.num_trains przed fork(), eliminując wyścig startowy.
 * 3. Uruchamia: zawiadowca -> kasa -> maszynista #0..N-1 -> generator (opcjonalnie).
 * 4. W pętli reap_all_children() koordynuje zamykanie po rolach lub awarię.
 * 5. Zapisuje podsumowanie, zamyka logger i usuwa wszystkie obiekty IPC.
 */
int main(int argc, char *argv[]) {
    SimConfig cfg;
    MetroRunOptions run_opts;
    metro_config_defaults(&cfg);

    int parse_rc = parse_cli_args(argc, argv, &cfg, &run_opts);
    if (parse_rc == 1) {
        return EXIT_SUCCESS;
    }
    if (parse_rc == -1 || metro_validate_config(&cfg) == -1) {
        return EXIT_FAILURE;
    }

    if (signals_install_shutdown_handlers() == -1) {
        return EXIT_FAILURE;
    }

    metro_print_config(&cfg);

    MetroIpc ipc;
    if (ipc_init_all(&ipc, &cfg) == -1) {
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_init(&logger, ipc.sem_id, "METRO", METRO_LOG_FILE, 1) == -1) {
        ipc_destroy_all(&ipc);
        return EXIT_FAILURE;
    }

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_destroy_all(&ipc);
        return EXIT_FAILURE;
    }

    ipc.shm->pid_metro = getpid();
    ipc.shm->simulation_running = 1;
    ipc.shm->station_open = 1;
    ipc.shm->current_train_idx = -1;
    ipc.shm->next_ticket_id = 1;
    /* Inicjalizacja z góry przed fork() eliminuje wyścig startowy (trains_active == 0). */
    ipc.shm->trains_active = cfg.num_trains;
    for (int i = 0; i < cfg.num_trains; ++i) {
        ipc.shm->trains[i].id = i;
        ipc.shm->trains[i].state = TRAIN_WAITING;
        ipc.shm->trains[i].direction = (i % 2 == 0) ? DIR_A : DIR_B;
    }

    logger_write_header(&logger, &cfg);
    logger_log(&logger, LOG_EVENT,
               "Zasoby IPC utworzone (prawa 0600); auto_SIGUSR1=%ds, auto_SIGUSR2=%ds, generator=%s.",
               run_opts.force_depart_sec, run_opts.close_after_sec,
               run_opts.no_passengers ? "OFF" : "ON");

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_destroy_all(&ipc);
        return EXIT_FAILURE;
    }

    ChildPids children;
    children_reset(&children);
    int spawn_failed = 0;
    char path_buf[512];

    if (build_bin_path(argv[0], "zawiadowca", path_buf, sizeof(path_buf)) == -1) {
        metro_error_msg("Zbyt długa ścieżka do programu zawiadowca.");
        spawn_failed = 1;
    } else {
        char flag_f[] = "-f";
        char flag_d[] = "-d";
        char force_buf[16];
        char close_buf[16];
        snprintf(force_buf, sizeof(force_buf), "%d", run_opts.force_depart_sec);
        snprintf(close_buf, sizeof(close_buf), "%d", run_opts.close_after_sec);
        char *child_argv[] = { path_buf, flag_f, force_buf, flag_d, close_buf, NULL };
        children.zawiadowca = spawn_child(path_buf, child_argv, &logger, "ZAWIADOWCA");
        if (children.zawiadowca == -1) {
            spawn_failed = 1;
        }
    }

    if (!spawn_failed) {
        if (build_bin_path(argv[0], "kasa", path_buf, sizeof(path_buf)) == -1) {
            metro_error_msg("Zbyt długa ścieżka do programu kasa.");
            spawn_failed = 1;
        } else {
            char *child_argv[] = { path_buf, NULL };
            children.kasa = spawn_child(path_buf, child_argv, &logger, "KASA");
            if (children.kasa == -1) {
                spawn_failed = 1;
            }
        }
    }

    for (int i = 0; i < cfg.num_trains && !spawn_failed; ++i) {
        if (build_bin_path(argv[0], "maszynista", path_buf, sizeof(path_buf)) == -1) {
            metro_error_msg("Zbyt długa ścieżka do programu maszynista.");
            spawn_failed = 1;
            break;
        }
        char id_buf[16];
        char label[32];
        snprintf(id_buf, sizeof(id_buf), "%d", i);
        snprintf(label, sizeof(label), "MASZYNISTA #%d", i);
        char *child_argv[] = { path_buf, id_buf, NULL };

        pid_t pid = spawn_child(path_buf, child_argv, &logger, label);
        if (pid == -1) {
            spawn_failed = 1;
            break;
        }
        children.maszynisci[i] = pid;
        children.maszynisci_count = i + 1;
    }

    if (!spawn_failed && !run_opts.no_passengers) {
        if (build_bin_path(argv[0], "pasazer", path_buf, sizeof(path_buf)) == -1) {
            metro_error_msg("Zbyt długa ścieżka do programu pasazer.");
            spawn_failed = 1;
        } else {
            char *child_argv[] = { path_buf, NULL };
            children.pasazer = spawn_child(path_buf, child_argv, &logger, "GENERATOR");
            if (children.pasazer == -1) {
                spawn_failed = 1;
            }
        }
    }

    int had_error = 0;
    if (spawn_failed) {
        mark_simulation_stopped(&ipc);
        terminate_children(&children);
        (void)reap_all_children(&children, &ipc, &logger, 1);
    } else {
        logger_log(&logger, LOG_INFO,
                   "Symulacja aktywna (SIGUSR1/SIGUSR2 -> zawiadowca pid=%ld, Ctrl+C -> metro pid=%ld).",
                   (long)children.zawiadowca, (long)getpid());
        had_error = reap_all_children(&children, &ipc, &logger, 0);
    }

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
        ipc.shm->simulation_running = 0;
        logger_write_summary(&logger, ipc.shm);
        if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }

    logger_close(&logger);
    ipc_destroy_all(&ipc);
    return (spawn_failed || had_error) ? EXIT_FAILURE : EXIT_SUCCESS;
}
