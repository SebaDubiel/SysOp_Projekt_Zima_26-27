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

int ipc_sem_create(MetroIpc *ipc, int max_concurrent) {
    if (ipc == NULL) {
        metro_error_msg("ipc_sem_create: przekazano NULL.");
        return -1;
    }
    if (max_concurrent < 1 || max_concurrent > METRO_MAX_CONCURRENT) {
        metro_error_msg("ipc_sem_create: niepoprawny limit procesów=%d [1..%d].",
                        max_concurrent, METRO_MAX_CONCURRENT);
        return -1;
    }

    key_t key = metro_make_key(METRO_PROJ_SEM);
    errno = 0;
    int id = semget(key, SEM_COUNT, IPC_CREAT | IPC_EXCL | METRO_IPC_PERMS);
    if (id == -1) {
        if (errno == EEXIST) {
            metro_error_msg("Zestaw semaforów już istnieje. Usuń pozostałości (ipcs -s / ipcrm -s).");
        } else {
            metro_warn("semget(create)");
        }
        return -1;
    }

    unsigned short init_vals[SEM_COUNT] = {
        [SEM_SHM_MUTEX]        = 1,
        [SEM_LOG_MUTEX]        = 1,
        [SEM_ENTRANCE_0]       = 1,
        [SEM_ENTRANCE_1]       = 1,
        [SEM_ENTRANCE_2]       = 1,
        [SEM_PLATFORM_READY]   = 0,
        [SEM_TRAIN_DEPART]     = 0,
        [SEM_STATION_CAPACITY] = (unsigned short)max_concurrent
    };

    union semun arg;
    arg.array = init_vals;
    errno = 0;
    if (semctl(id, 0, SETALL, arg) == -1) {
        metro_warn("semctl(SETALL)");
        union semun rm_arg;
        rm_arg.val = 0;
        if (semctl(id, 0, IPC_RMID, rm_arg) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semctl(IPC_RMID po błędzie SETALL)");
        }
        return -1;
    }

    ipc->sem_id = id;
    return 0;
}

int ipc_sem_attach_existing(MetroIpc *ipc) {
    if (ipc == NULL) {
        metro_error_msg("ipc_sem_attach_existing: przekazano NULL.");
        return -1;
    }

    key_t key = metro_make_key(METRO_PROJ_SEM);
    errno = 0;
    int id = semget(key, 0, METRO_IPC_PERMS);
    if (id == -1) {
        metro_warn("semget(attach)");
        return -1;
    }

    ipc->sem_id = id;
    return 0;
}

void ipc_sem_destroy(MetroIpc *ipc) {
    if (ipc == NULL || ipc->sem_id == -1) {
        return;
    }
    union semun rm_arg;
    rm_arg.val = 0;
    errno = 0;
    if (semctl(ipc->sem_id, 0, IPC_RMID, rm_arg) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        metro_warn("semctl(IPC_RMID)");
    }
    ipc->sem_id = -1;
}

int ipc_sem_op(int sem_id, unsigned short sem_num, short delta, short flags,
               int retry_eintr) {
    struct sembuf op;
    op.sem_num = sem_num;
    op.sem_op = delta;
    op.sem_flg = flags;

    while (1) {
        errno = 0;
        if (semop(sem_id, &op, 1) == 0) {
            return 0;
        }
        if (errno == EINTR && retry_eintr) {
            continue;
        }
        return -1;
    }
}

int ipc_sem_lock(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, -1, SEM_UNDO, 1);
}

int ipc_sem_unlock(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, 1, SEM_UNDO, 1);
}

int ipc_sem_wait(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, -1, 0, 1);
}

int ipc_sem_wait_intr(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, -1, 0, 0);
}

int ipc_sem_post(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, 1, 0, 1);
}

int ipc_msg_create(int proj_id, int *out_id) {
    if (out_id == NULL) {
        metro_error_msg("ipc_msg_create: przekazano NULL.");
        return -1;
    }

    key_t key = metro_make_key(proj_id);
    errno = 0;
    int id = msgget(key, IPC_CREAT | IPC_EXCL | METRO_IPC_PERMS);
    if (id == -1) {
        if (errno == EEXIST) {
            metro_error_msg("Kolejka komunikatów (proj='%c') już istnieje (ipcs -q / ipcrm -q).",
                            (char)proj_id);
        } else {
            metro_warn("msgget(create)");
        }
        return -1;
    }

    *out_id = id;
    return 0;
}

int ipc_msg_attach_existing(int proj_id, int *out_id) {
    if (out_id == NULL) {
        metro_error_msg("ipc_msg_attach_existing: przekazano NULL.");
        return -1;
    }

    key_t key = metro_make_key(proj_id);
    errno = 0;
    int id = msgget(key, METRO_IPC_PERMS);
    if (id == -1) {
        metro_warn("msgget(attach)");
        return -1;
    }

    *out_id = id;
    return 0;
}

void ipc_msg_destroy(int *msg_id) {
    if (msg_id == NULL || *msg_id == -1) {
        return;
    }
    errno = 0;
    if (msgctl(*msg_id, IPC_RMID, NULL) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        metro_warn("msgctl(IPC_RMID)");
    }
    *msg_id = -1;
}

int ipc_msg_send(int msg_id, const void *msg, size_t payload_size,
                 int msg_flags, int retry_eintr) {
    while (1) {
        errno = 0;
        if (msgsnd(msg_id, msg, payload_size, msg_flags) == 0) {
            return 0;
        }
        if (errno == EINTR && retry_eintr) {
            continue;
        }
        return -1;
    }
}

ssize_t ipc_msg_recv(int msg_id, void *msg, size_t payload_size,
                     long msg_type, int msg_flags, int retry_eintr) {
    while (1) {
        errno = 0;
        ssize_t n = msgrcv(msg_id, msg, payload_size, msg_type, msg_flags);
        if (n >= 0) {
            return n;
        }
        if (errno == EINTR && retry_eintr) {
            continue;
        }
        return -1;
    }
}

int ipc_init_all(MetroIpc *ipc, const SimConfig *cfg) {
    if (ipc == NULL || cfg == NULL) {
        metro_error_msg("ipc_init_all: przekazano NULL.");
        return -1;
    }

    ipc_reset(ipc);

    if (ipc_shm_create(ipc) == -1 ||
        ipc_sem_create(ipc, cfg->max_concurrent_proc) == -1 ||
        ipc_msg_create(METRO_PROJ_MSG_TICKET, &ipc->msg_ticket_id) == -1 ||
        ipc_msg_create(METRO_PROJ_MSG_BOARD, &ipc->msg_board_id) == -1) {
        ipc_destroy_all(ipc);
        return -1;
    }

    ipc->shm->cfg = *cfg;
    return 0;
}

int ipc_attach_all(MetroIpc *ipc) {
    if (ipc == NULL) {
        metro_error_msg("ipc_attach_all: przekazano NULL.");
        return -1;
    }

    ipc_reset(ipc);

    if (ipc_shm_attach_existing(ipc) == -1 ||
        ipc_sem_attach_existing(ipc) == -1 ||
        ipc_msg_attach_existing(METRO_PROJ_MSG_TICKET, &ipc->msg_ticket_id) == -1 ||
        ipc_msg_attach_existing(METRO_PROJ_MSG_BOARD, &ipc->msg_board_id) == -1) {
        ipc_detach_all(ipc);
        return -1;
    }

    return 0;
}

void ipc_detach_all(MetroIpc *ipc) {
    if (ipc == NULL) {
        return;
    }
    ipc_shm_detach(ipc);
    ipc->shm_id = -1;
    ipc->sem_id = -1;
    ipc->msg_ticket_id = -1;
    ipc->msg_board_id = -1;
}

void ipc_destroy_all(MetroIpc *ipc) {
    if (ipc == NULL) {
        return;
    }
    ipc_shm_destroy(ipc);
    ipc_sem_destroy(ipc);
    ipc_msg_destroy(&ipc->msg_ticket_id);
    ipc_msg_destroy(&ipc->msg_board_id);
}
