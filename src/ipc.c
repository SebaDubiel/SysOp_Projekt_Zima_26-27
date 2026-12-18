#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "ipc.h"
#include "common.h"

#include <errno.h>
#include <string.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>

/* Linux/glibc pod _XOPEN_SOURCE=700 wymaga własnej deklaracji union semun. */
union semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

void ipc_reset(MetroIpc *ipc) {
    if (ipc == NULL) {
        return;
    }
    ipc->shm_id = -1;
    ipc->sem_id = -1;
    ipc->msg_ticket_id = -1;
    ipc->msg_board_id = -1;
    ipc->shm = NULL;
}

int ipc_shm_create(MetroIpc *ipc) {
    if (ipc == NULL) {
        metro_error_msg("ipc_shm_create: przekazano NULL.");
        return -1;
    }

    key_t key = metro_make_key(METRO_PROJ_SHM);
    errno = 0;
    int id = shmget(key, sizeof(StationShm), IPC_CREAT | IPC_EXCL | METRO_IPC_PERMS);
    if (id == -1) {
        if (errno == EEXIST) {
            metro_error_msg("Segment SHM już istnieje. Usuń pozostałości (ipcs -m / ipcrm -m).");
        } else {
            metro_warn("shmget(create)");
        }
        return -1;
    }

    errno = 0;
    void *ptr = shmat(id, NULL, 0);
    if (ptr == (void *)-1) {
        metro_warn("shmat(create)");
        if (shmctl(id, IPC_RMID, NULL) == -1 && errno != EIDRM && errno != EINVAL) {
            metro_warn("shmctl(IPC_RMID po błędzie shmat)");
        }
        return -1;
    }

    memset(ptr, 0, sizeof(StationShm));
    ipc->shm_id = id;
    ipc->shm = (StationShm *)ptr;
    return 0;
}

int ipc_shm_attach_existing(MetroIpc *ipc) {
    if (ipc == NULL) {
        metro_error_msg("ipc_shm_attach_existing: przekazano NULL.");
        return -1;
    }

    key_t key = metro_make_key(METRO_PROJ_SHM);
    errno = 0;
    int id = shmget(key, 0, METRO_IPC_PERMS);
    if (id == -1) {
        metro_warn("shmget(attach)");
        return -1;
    }

    errno = 0;
    void *ptr = shmat(id, NULL, 0);
    if (ptr == (void *)-1) {
        metro_warn("shmat(attach)");
        return -1;
    }

    ipc->shm_id = id;
    ipc->shm = (StationShm *)ptr;
    return 0;
}

void ipc_shm_detach(MetroIpc *ipc) {
    if (ipc == NULL || ipc->shm == NULL) {
        return;
    }
    errno = 0;
    if (shmdt(ipc->shm) == -1) {
        metro_warn("shmdt");
    }
    ipc->shm = NULL;
}

void ipc_shm_destroy(MetroIpc *ipc) {
    if (ipc == NULL) {
        return;
    }
    ipc_shm_detach(ipc);
    if (ipc->shm_id != -1) {
        errno = 0;
        if (shmctl(ipc->shm_id, IPC_RMID, NULL) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("shmctl(IPC_RMID)");
        }
        ipc->shm_id = -1;
    }
}
