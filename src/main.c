#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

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
                /* Górny zakres względem P sprawdza później metro_validate_config(). */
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

    /* Kolejność blokad w całym projekcie: SEM_SHM_MUTEX -> SEM_LOG_MUTEX. */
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
    ipc.shm->simulation_running = 0;
    logger_write_summary(&logger, ipc.shm);

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    logger_close(&logger);
    ipc_destroy_all(&ipc);
    return EXIT_SUCCESS;
}
