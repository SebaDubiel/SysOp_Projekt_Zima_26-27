#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file pasazer.c
 * @brief Program dwutrybowy (bin/pasazer):
 *        - domyślnie generator tworzący procesy pasażerów z limitem współbieżności
 *          max_concurrent_proc (ChildList + SEM_STATION_CAPACITY),
 *        - z flagą "--worker": pojedynczy proces pasażera (fork + execv samego siebie).
 */

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "passenger.h"
#include "signals.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/** Stałorozmiarowa lista PID-ów aktywnych procesów potomnych pasażerów. */
typedef struct {
    pid_t pids[METRO_MAX_CONCURRENT];
    int capacity;
    int active;
} ChildList;

/** Inicjuje pustą listę potomków o efektywnej pojemności capacity. */
static void child_list_init(ChildList *list, int capacity) {
    list->capacity = (capacity > METRO_MAX_CONCURRENT)
                         ? METRO_MAX_CONCURRENT : capacity;
    list->active = 0;
    for (int i = 0; i < METRO_MAX_CONCURRENT; ++i) {
        list->pids[i] = -1;
    }
}

/** Zapisuje nowy PID potomka w pierwszym wolnym slocie listy. */
static void child_list_add(ChildList *list, pid_t pid) {
    for (int i = 0; i < list->capacity; ++i) {
        if (list->pids[i] <= 0) {
            list->pids[i] = pid;
            list->active++;
            return;
        }
    }
}

/** Usuwa podany PID z listy; zwraca 1 jeśli znaleziono, w przeciwnym razie 0. */
static int child_list_remove(ChildList *list, pid_t pid) {
    for (int i = 0; i < list->capacity; ++i) {
        if (list->pids[i] == pid) {
            list->pids[i] = -1;
            if (list->active > 0) {
                list->active--;
            }
            return 1;
        }
    }
    return 0;
}

/** Wysyła SIGTERM do wszystkich aktywnych procesów pasażerów (ignoruje ESRCH). */
static void terminate_children(const ChildList *list) {
    for (int i = 0; i < list->capacity; ++i) {
            if (list->pids[i] > 0) {
            errno = 0;
            if (kill(list->pids[i], SIGTERM) == -1 && errno != ESRCH) {
                metro_warn("kill(SIGTERM pasazer)");
            }
        }
    }
}

/** Zwalnia jeden slot semafora SEM_STATION_CAPACITY po wyjściu procesu lub błędzie fork(). */
static void release_capacity_slot(const MetroIpc *ipc) {
    if (ipc_sem_post(ipc->sem_id, SEM_STATION_CAPACITY) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        metro_warn("semop(post SEM_STATION_CAPACITY)");
    }
}

/**
 * Obsługuje odebrany przez waitpid() proces potomny: usuwa PID z listy,
 * zwalnia slot SEM_STATION_CAPACITY, zmniejsza active_passengers w SHM
 * i loguje ewentualny niezerowy kod wyjścia lub nieoczekiwany sygnał.
 */
static void record_reaped_child(ChildList *list, pid_t pid, int status,
                                const MetroIpc *ipc, MetroLogger *logger) {
    if (!child_list_remove(list, pid)) {
        return;
    }

    release_capacity_slot(ipc);

    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        if (ipc->shm->active_passengers > 0) {
            ipc->shm->active_passengers--;
        }
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }

    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code != 0) {
            logger_log(logger, (code == 127) ? LOG_ERROR : LOG_WARN,
                       "Proces pasazera pid=%ld zakonczyl sie kodem %d.",
                       (long)pid, code);
        }
    } else if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        if (sig != SIGTERM && sig != SIGINT) {
            logger_log(logger, LOG_WARN,
                       "Proces pasazera pid=%ld przerwany sygnalem %d.",
                       (long)pid, sig);
        }
    }
}

/** Nieblokująco (WNOHANG) zbiera wszystkie już zakończone procesy pasażerów. */
static void reap_nonblocking(ChildList *list, const MetroIpc *ipc,
                             MetroLogger *logger) {
    while (list->active > 0) {
        int status = 0;
        errno = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) {
            if (pid == -1 && errno == EINTR) {
                continue;
            }
            if (pid == -1 && errno != ECHILD) {
                metro_warn("waitpid(WNOHANG)");
            }
            break;
        }
        record_reaped_child(list, pid, status, ipc, logger);
    }
}

/** Blokująco czeka na zakończenie jednego procesu potomnego (gdy osiągnięto limit C). */
static void reap_one_blocking(ChildList *list, const MetroIpc *ipc,
                              MetroLogger *logger) {
    while (list->active > 0) {
        int status = 0;
        errno = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid == -1) {
            if (errno == EINTR) {
                if (signals_stop_requested()) {
                    return;
                }
                continue;
            }
            if (errno != ECHILD) {
                metro_warn("waitpid");
            }
            return;
        }
        record_reaped_child(list, pid, status, ipc, logger);
        return;
    }
}

/**
 * Blokująco zbiera wszystkie pozostałe procesy pasażerów przy kończeniu generatora.
 * Po otrzymaniu SIGINT/SIGTERM jednorazowo rozsyła SIGTERM do żywych potomków.
 */
static void reap_all_blocking(ChildList *list, const MetroIpc *ipc,
                              MetroLogger *logger, int stop_already_sent) {
    int stop_sent = stop_already_sent;

    while (list->active > 0) {
        if (!stop_sent && signals_stop_requested()) {
            stop_sent = 1;
            logger_log(logger, LOG_SIGNAL,
                       "Generator otrzymal sygnal=%d; zatrzymuje aktywnych pasazerow (%d).",
                       signals_last_stop_signal(), list->active);
            terminate_children(list);
        }

        int status = 0;
        errno = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid == -1) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != ECHILD) {
                metro_warn("waitpid(all)");
            }
            break;
        }
        record_reaped_child(list, pid, status, ipc, logger);
    }
}

/**
 * Losuje odstęp napływu kolejnego pasażera [spawn_min_ms..spawn_max_ms]
 * i usypia generator przez nanosleep() z wznawianiem po EINTR (chyba że stop).
 */
static int sleep_spawn_delay(unsigned int *seed, const SimConfig *cfg) {
    int min_ms = (cfg->spawn_min_ms >= 0) ? cfg->spawn_min_ms : 0;
    int max_ms = (cfg->spawn_max_ms >= min_ms) ? cfg->spawn_max_ms : min_ms;
    int delay_ms = min_ms;
    if (max_ms > min_ms) {
        unsigned int span = (unsigned int)(max_ms - min_ms + 1);
        delay_ms = min_ms + (int)(rand_r(seed) % span);
    }
    if (delay_ms <= 0) {
        return 0;
    }

    struct timespec req;
    struct timespec rem;
    req.tv_sec = delay_ms / 1000;
    req.tv_nsec = (long)(delay_ms % 1000) * 1000000L;

    while (nanosleep(&req, &rem) == -1) {
        if (errno == EINTR) {
            if (signals_stop_requested()) {
                return -1;
            }
            req = rem;
            continue;
        }
        return -1;
    }
    return 0;
}

/**
 * Tworzy nowy proces pasażera przez fork() + execv() na tym samym pliku wykonywalnym
 * z argumentami "--worker <dir> <age> <guardian> <bike> <vip> <skip_ticket>".
 * Przed fork() opróżnia bufory stdio; przy błędzie execv() kończy przez _exit(127).
 */
static pid_t spawn_worker(const char *self_path, const PassengerProfile *p,
                          MetroLogger *logger) {
    char dir_s[8];
    char age_s[8];
    char guard_s[8];
    char bike_s[8];
    char vip_s[8];
    char skip_s[8];
    char self_buf[512];
    char mode_buf[] = "--worker";

    int path_n = snprintf(self_buf, sizeof(self_buf), "%s", self_path);
    if (path_n < 0 || (size_t)path_n >= sizeof(self_buf)) {
        metro_error_msg("Zbyt długa ścieżka do programu pasazer.");
        return -1;
    }

    snprintf(dir_s, sizeof(dir_s), "%d", (int)p->direction);
    snprintf(age_s, sizeof(age_s), "%d", p->age);
    snprintf(guard_s, sizeof(guard_s), "%d", p->has_guardian);
    snprintf(bike_s, sizeof(bike_s), "%d", p->has_bike);
    snprintf(vip_s, sizeof(vip_s), "%d", p->is_vip);
    snprintf(skip_s, sizeof(skip_s), "%d", p->skip_ticket);

    char *const worker_argv[] = {
        self_buf, mode_buf, dir_s, age_s, guard_s, bike_s, vip_s, skip_s, NULL
    };

    fflush(NULL);
    errno = 0;
    pid_t pid = fork();
    if (pid == -1) {
        metro_warn("fork(pasazer)");
        logger_log(logger, LOG_ERROR, "Nie udalo sie uruchomic procesu pasazera (fork).");
        return -1;
    }
    if (pid == 0) {
        execv(self_buf, worker_argv);
        metro_warn("execv(pasazer --worker)");
        _exit(127);
    }
    return pid;
}

/** Parsuje i waliduje argumenty trybu --worker, wyliczając seats_needed (1 lub 2). */
static int parse_worker_args(int argc, char *argv[], PassengerProfile *out) {
    if (argc != 8) {
        metro_error_msg("Użycie wewnętrzne: %s --worker <dir> <age> <guardian> <bike> <vip> <skip_ticket>",
                        argv[0]);
        return -1;
    }

    int dir = 0;
    memset(out, 0, sizeof(*out));
    if (metro_parse_int(argv[2], 0, 1, &dir) == -1 ||
        metro_parse_int(argv[3], 0, METRO_MAX_AGE, &out->age) == -1 ||
        metro_parse_int(argv[4], 0, 1, &out->has_guardian) == -1 ||
        metro_parse_int(argv[5], 0, 1, &out->has_bike) == -1 ||
        metro_parse_int(argv[6], 0, 1, &out->is_vip) == -1 ||
        metro_parse_int(argv[7], 0, 1, &out->skip_ticket) == -1) {
        metro_error_msg("Niepoprawne argumenty trybu --worker.");
        return -1;
    }

    out->direction = (dir == 0) ? DIR_A : DIR_B;
    out->seats_needed = out->has_guardian ? 2 : 1;
    return passenger_validate_profile(out);
}

/** Uruchamia pełny cykl życia pojedynczego pasażera w trybie --worker. */
static int run_worker_mode(int argc, char *argv[]) {
    PassengerProfile profile;
    if (parse_worker_args(argc, argv, &profile) == -1) {
        return EXIT_FAILURE;
    }

    if (signals_install_shutdown_handlers() == -1) {
        return EXIT_FAILURE;
    }

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_attach(&logger, ipc.sem_id, "PASAZER", METRO_LOG_FILE, 1) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    unsigned int seed = (unsigned int)time(NULL) ^
                        ((unsigned int)getpid() * 2654435761u);

    PassengerResult res = passenger_run_lifecycle(&ipc, &logger, &profile, &seed);

    logger_close(&logger);
    ipc_detach_all(&ipc);
    return (res == PASSENGER_ERROR) ? EXIT_FAILURE : EXIT_SUCCESS;
}

/** Wypisuje instrukcję użycia generatora pasażerów (w tym opcje testowe -e, -u, -v). */
static void print_usage(const char *prog) {
    printf("Użycie: %s [opcje]\n", (prog != NULL) ? prog : "./bin/pasazer");
    printf("  -m <1..%d>   nadpisz liczbę generowanych pasażerów\n",
           METRO_MAX_PASSENGERS);
    printf("  -e <0..100>    procent pasażerów bez biletu (domyślnie 0)\n");
    printf("  -u <0..100>    procent dzieci <8 lat bez opiekuna (domyślnie 0)\n");
    printf("  -v <0..1000>   nadpisz promile VIP (domyślnie z konfiguracji stacji)\n");
    printf("  -h             wyświetla tę pomoc\n");
}

/** Parsuje argumenty generatora. Zwraca: 0 = OK, 1 = pomoc (-h), -1 = błąd argumentów. */
static int parse_gen_args(int argc, char *argv[], PassengerGenOptions *opts) {
    passenger_gen_options_defaults(opts);
    opterr = 0;
    int opt;

    while ((opt = getopt(argc, argv, ":m:e:u:v:h")) != -1) {
        switch (opt) {
            case 'm':
                if (metro_parse_int(optarg, 1, METRO_MAX_PASSENGERS,
                                    &opts->total_passengers) == -1) {
                    metro_error_msg("Niepoprawna wartość -m '%s' [1..%d].",
                                    optarg, METRO_MAX_PASSENGERS);
                    return -1;
                }
                break;
            case 'e':
                if (metro_parse_int(optarg, 0, 100,
                                    &opts->no_ticket_percent) == -1) {
                    metro_error_msg("Niepoprawna wartość -e '%s' [0..100].", optarg);
                    return -1;
                }
                break;
            case 'u':
                if (metro_parse_int(optarg, 0, 100,
                                    &opts->unacc_child_percent) == -1) {
                    metro_error_msg("Niepoprawna wartość -u '%s' [0..100].", optarg);
                    return -1;
                }
                break;
            case 'v':
                if (metro_parse_int(optarg, 0, 1000,
                                    &opts->vip_permille) == -1) {
                    metro_error_msg("Niepoprawna wartość -v '%s' [0..1000].", optarg);
                    return -1;
                }
                break;
            case 'h':
                print_usage(argv[0]);
                return 1;
            case ':':
                metro_error_msg("Opcja -%c wymaga argumentu.", optopt);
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

/**
 * Punkt wejścia bin/pasazer. Przełącza na run_worker_mode() dla "--worker",
 * w przeciwnym razie uruchamia pętlę generatora:
 *
 * Pseudokod generatora:
 *   odczytaj SimConfig z StationShm (limit total, limit współbieżności max_conc)
 *   dla i := 0..total-1 (dopóki nie otrzymano SIGINT/SIGTERM):
 *       reap_nonblocking(); jeśli active >= max_conc -> reap_one_blocking()
 *       sprawdź pod SEM_SHM_MUTEX, czy station_open && simulation_running
 *       zajmij slot SEM_STATION_CAPACITY (blokująco, bez busy waiting)
 *       wylosuj profil (kierunek, wiek, opiekun -> seats_needed, rower, VIP, bez biletu)
 *       utwórz proces potomny spawn_worker() (fork + execv "--worker")
 *       przy błędzie -> zwolnij slot i przerwij
 *       dodaj PID do ChildList; zwiększ passengers_spawned += seats_needed i active_passengers
 *       odczekaj losowy odstęp spawn_min_ms..spawn_max_ms
 *   reap_all_blocking() (czeka na wszystkie uruchomione procesy potomne)
 */
int main(int argc, char *argv[]) {
    if (argc >= 2 && strcmp(argv[1], "--worker") == 0) {
        return run_worker_mode(argc, argv);
    }

    PassengerGenOptions opts;
    int parse_rc = parse_gen_args(argc, argv, &opts);
    if (parse_rc == 1) {
        return EXIT_SUCCESS;
    }
    if (parse_rc == -1) {
        return EXIT_FAILURE;
    }

    if (signals_install_shutdown_handlers() == -1) {
        return EXIT_FAILURE;
    }

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_attach(&logger, ipc.sem_id, "GENERATOR", METRO_LOG_FILE, 1) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    SimConfig cfg;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }
    cfg = ipc.shm->cfg;
    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    int total = (opts.total_passengers >= 0)
                    ? opts.total_passengers : cfg.total_passengers;
    int max_conc = cfg.max_concurrent_proc;
    if (max_conc > METRO_MAX_CONCURRENT) {
        max_conc = METRO_MAX_CONCURRENT;
    }
    if (max_conc < 1) {
        max_conc = 1;
    }

    unsigned int seed = (unsigned int)time(NULL) ^
                        ((unsigned int)getpid() * 2654435761u);

    ChildList children;
    child_list_init(&children, max_conc);

    logger_log(&logger, LOG_INFO,
               "Generator pasazerow uruchomiony (cel=%d procesow, limit_akt=%d, naplyw=%d..%dms).",
               total, max_conc, cfg.spawn_min_ms, cfg.spawn_max_ms);

    int spawned_procs = 0;
    int spawned_people = 0;
    int spawn_error = 0;

    for (int i = 0; i < total && !signals_stop_requested(); ++i) {
        /* 1. Zbieramy zakończone procesy i pilnujemy limitu max_conc bez busy waiting. */
        reap_nonblocking(&children, &ipc, &logger);
        if (children.active >= max_conc) {
            reap_one_blocking(&children, &ipc, &logger);
            if (signals_stop_requested()) {
                break;
            }
        }

        /* 2. Sprawdzamy, czy stacja jest nadal otwarta. */
        int open = 0;
        int running = 0;
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno == EINTR && signals_stop_requested()) {
                break;
            }
            spawn_error = 1;
            break;
        }
        open = ipc.shm->station_open;
        running = ipc.shm->simulation_running;
        if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
            spawn_error = 1;
            break;
        }
        if (!open || !running) {
            logger_log(&logger, LOG_INFO,
                       "Stacja zamknieta — generator przerywa tworzenie po %d/%d procesach.",
                       spawned_procs, total);
            break;
        }

        /* 3. Rezerwujemy slot SEM_STATION_CAPACITY (zwalniany po waitpid). */
        if (ipc_sem_wait_intr(ipc.sem_id, SEM_STATION_CAPACITY) == -1) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != EIDRM && errno != EINVAL) {
                metro_warn("semop(wait SEM_STATION_CAPACITY)");
                spawn_error = 1;
            }
            break;
        }

        PassengerProfile profile;
        passenger_generate_profile(&seed, &cfg, &opts, &profile);

        pid_t pid = spawn_worker(argv[0], &profile, &logger);
        if (pid == -1) {
            release_capacity_slot(&ipc);
            spawn_error = 1;
            break;
        }

        child_list_add(&children, pid);
        spawned_procs++;
        spawned_people += profile.seats_needed;

        /* Liczymy osoby (seats_needed), by zachowac rownanie: spawned = delivered + rejected. */
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            ipc.shm->passengers_spawned += profile.seats_needed;
            ipc.shm->active_passengers++;
            if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1 &&
                errno != EIDRM && errno != EINVAL) {
                metro_warn("semop(unlock SEM_SHM_MUTEX)");
            }
        }

        if (i + 1 < total && sleep_spawn_delay(&seed, &cfg) == -1) {
            break;
        }
    }

    reap_all_blocking(&children, &ipc, &logger, 0);

    logger_log(&logger, LOG_INFO,
               "Generator konczy prace (uruchomiono=%d procesow / %d osob, sygnal=%d).",
               spawned_procs, spawned_people, signals_last_stop_signal());

    logger_close(&logger);
    ipc_detach_all(&ipc);
    return spawn_error ? EXIT_FAILURE : EXIT_SUCCESS;
}
