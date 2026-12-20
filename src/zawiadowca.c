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
    (void)argc;
    (void)argv;
    if (signals_install_shutdown_handlers() == -1) {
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

    ipc.shm->pid_zawiadowca = getpid();

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    logger_log(&logger, LOG_INFO, "Zawiadowca uruchomiony i gotowy.");

    signals_wait_for_stop();

    logger_log(&logger, LOG_INFO, "Zawiadowca konczy prace (sygnal=%d).",
               signals_last_stop_signal());

    logger_close(&logger);
    ipc_detach_all(&ipc);
    return EXIT_SUCCESS;
}
