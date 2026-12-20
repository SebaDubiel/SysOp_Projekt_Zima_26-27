#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "signals.h"

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    if (argc != 2) {
        metro_error_msg("Użycie wewnętrzne: %s <train_id>",
                        (argc > 0 && argv[0] != NULL) ? argv[0] : "maszynista");
        return EXIT_FAILURE;
    }

    int train_id = -1;
    if (metro_parse_int(argv[1], 0, METRO_MAX_TRAINS - 1, &train_id) == -1) {
        metro_error_msg("Niepoprawny identyfikator pociągu: '%s'.", argv[1]);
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
    if (logger_attach(&logger, ipc.sem_id, "MASZYNISTA", METRO_LOG_FILE, 1) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    if (train_id >= ipc.shm->cfg.num_trains) {
        int max_id = ipc.shm->cfg.num_trains - 1;
        ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        metro_error_msg("Identyfikator pociągu #%d poza zakresem [0..%d].",
                        train_id, max_id);
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    ipc.shm->trains[train_id].pid = getpid();
    ipc.shm->trains_active++;
    MetroDirection dir = ipc.shm->trains[train_id].direction;

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    logger_log(&logger, LOG_INFO, "Maszynista skladu #%d uruchomiony (kierunek=%s).",
               train_id, metro_dir_str(dir));

    signals_wait_for_stop();

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
        ipc.shm->trains[train_id].state = TRAIN_FINISHED;
        if (ipc.shm->trains_active > 0) {
            ipc.shm->trains_active--;
        }
        if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }

    logger_log(&logger, LOG_INFO, "Maszynista skladu #%d konczy prace (sygnal=%d).",
               train_id, signals_last_stop_signal());

    logger_close(&logger);
    ipc_detach_all(&ipc);
    return EXIT_SUCCESS;
}
