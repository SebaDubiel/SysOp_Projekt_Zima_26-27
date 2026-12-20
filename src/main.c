#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "signals.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    pid_t zawiadowca;
    pid_t kasa;
    pid_t maszynisci[METRO_MAX_TRAINS];
    int maszynisci_count;
} ChildPids;

static void children_reset(ChildPids *children) {
    children->zawiadowca = -1;
    children->kasa = -1;
    children->maszynisci_count = 0;
    for (int i = 0; i < METRO_MAX_TRAINS; i++) {
        children->maszynisci[i] = -1;
    }
}

static int children_active_count(const ChildPids *children) {
    int count = 0;
    if (children->zawiadowca > 0) {
        count++;
    }
    if (children->kasa > 0) {
        count++;
    }
    for (int i = 0; i < children->maszynisci_count; i++) {
        if (children->maszynisci[i] > 0) {
            count++;
        }
    }
    return count;
}

static void kill_child_if_alive(pid_t pid) {
    if (pid <= 0) {
        return;
    }
    errno = 0;
    if (kill(pid, SIGTERM) == -1 && errno != ESRCH) {
        metro_warn("kill(SIGTERM)");
    }
}

static void terminate_children(const ChildPids *children) {
    kill_child_if_alive(children->zawiadowca);
    kill_child_if_alive(children->kasa);
    for (int i = 0; i < children->maszynisci_count; i++) {
        kill_child_if_alive(children->maszynisci[i]);
    }
}

static void clear_child_pid(ChildPids *children, pid_t pid,
                            char *label, size_t label_size) {
    if (children->zawiadowca == pid) {
        children->zawiadowca = -1;
        snprintf(label, label_size, "ZAWIADOWCA");
        return;
    }
    if (children->kasa == pid) {
        children->kasa = -1;
        snprintf(label, label_size, "KASA");
        return;
    }
    for (int i = 0; i < children->maszynisci_count; i++) {
        if (children->maszynisci[i] == pid) {
            children->maszynisci[i] = -1;
            snprintf(label, label_size, "MASZYNISTA #%d", i);
            return;
        }
    }
    snprintf(label, label_size, "NIEZNANY");
}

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

static pid_t spawn_child(const char *bin_path, char *const argv[],
                         MetroLogger *logger, const char *label) {
    fflush(NULL);

    errno = 0;
    pid_t pid = fork();
    if (pid == -1) {
        metro_warn("fork");
        logger_log(logger, LOG_ERROR, "Nie udalo sie uruchomic %s (fork).", label);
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

static void mark_simulation_stopped(MetroIpc *ipc) {
    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        ipc->shm->simulation_running = 0;
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }
}

static void reap_all_children(ChildPids *children, MetroIpc *ipc,
                              MetroLogger *logger, int initial_stop_sent) {
    int stop_sent = initial_stop_sent;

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
            break;
        }

        char label[32];
        clear_child_pid(children, pid, label, sizeof(label));

        if (WIFEXITED(status)) {
            logger_log(logger, LOG_INFO, "Proces %s (pid=%ld) zakonczyl sie kodem %d.",
                       label, (long)pid, WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            logger_log(logger, LOG_WARN, "Proces %s (pid=%ld) przerwany sygnalem %d.",
                       label, (long)pid, WTERMSIG(status));
        }

        if (!stop_sent) {
            stop_sent = 1;
            logger_log(logger, LOG_WARN,
                       "Wczesne zakonczenie procesu %s; zatrzymuje pozostale.", label);
            mark_simulation_stopped(ipc);
            terminate_children(children);
        }
    }
}

/**
 * Zwraca: 0 = OK, 1 = wyświetlono pomoc (-h), -1 = błąd argumentów.
 */
static int parse_cli_args(int argc, char *argv[], SimConfig *cfg) {
    opterr = 0;
    int opt;

    while ((opt = getopt(argc, argv, ":n:p:r:t:m:c:b:h")) != -1) {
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

int main(int argc, char *argv[]) {
    SimConfig cfg;
    metro_config_defaults(&cfg);

    int parse_rc = parse_cli_args(argc, argv, &cfg);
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
    for (int i = 0; i < cfg.num_trains; i++) {
        ipc.shm->trains[i].id = i;
        ipc.shm->trains[i].state = TRAIN_WAITING;
        ipc.shm->trains[i].direction = (i % 2 == 0) ? DIR_A : DIR_B;
    }

    logger_write_header(&logger, &cfg);
    logger_log(&logger, LOG_EVENT, "Zasoby IPC utworzone (prawa 0600); stacja zainicjalizowana.");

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
        char *child_argv[] = { path_buf, NULL };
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

    for (int i = 0; i < cfg.num_trains && !spawn_failed; i++) {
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

    if (spawn_failed) {
        mark_simulation_stopped(&ipc);
        terminate_children(&children);
        reap_all_children(&children, &ipc, &logger, 1);
    } else {
        logger_log(&logger, LOG_INFO,
                   "Wszystkie procesy sterujace aktywne (Ctrl+C lub kill -TERM %ld aby zakonczyc).",
                   (long)getpid());
        reap_all_children(&children, &ipc, &logger, 0);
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
    return spawn_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
