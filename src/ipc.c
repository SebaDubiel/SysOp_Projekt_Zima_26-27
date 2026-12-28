#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file ipc.c
 * @brief Warstwa obsługi zasobów System V IPC (pamięć dzielona, semafory,
 *        kolejki komunikatów) z minimalnymi uprawnieniami METRO_IPC_PERMS.
 *
 * Uwaga projektowa:
 * - Muteksy używają flagi SEM_UNDO (ochrona przed zakleszczeniem po awarii procesu).
 * - Semafory zliczające/sygnalizacyjne działają bez SEM_UNDO, aby zakończenie
 *   procesu nie cofało przekazanego żetonu/zdarzenia.
 * - Niskopoziomowe operacje semop/msgsnd/msgrcv pozostawiają errno wywołującemu,
 *   aby ten mógł osobno obsłużyć EINTR, EAGAIN, ENOMSG czy EIDRM.
 */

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

/**
 * Zeruje deskryptory i wskaźnik pamięci dzielonej w strukturze MetroIpc.
 */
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

/**
 * Tworzy nowy segment pamięci dzielonej StationShm (IPC_CREAT | IPC_EXCL),
 * podłącza go i zeruje. W razie błędu shmat() natychmiast usuwa segment (IPC_RMID).
 */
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

/**
 * Otwiera istniejący segment pamięci dzielonej i dołącza go do przestrzeni adresowej.
 */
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

/**
 * Odłącza pamięć dzieloną od bieżącego procesu (bez jej usuwania z systemu).
 */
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

/**
 * Odłącza pamięć dzieloną i oznacza ją do usunięcia (IPC_RMID).
 * Ignoruje EIDRM/EINVAL na wypadek wcześniejszego usunięcia segmentu.
 */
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

/**
 * Tworzy zestaw SEM_COUNT semaforów (IPC_CREAT | IPC_EXCL) i inicjuje wartości:
 * - muteksy (SHM, LOG, wejścia 0..2) = 1,
 * - zdarzenia (PLATFORM_READY, TRAIN_DEPART) = 0,
 * - pojemność stacji (STATION_CAPACITY) = max_concurrent.
 * Przy błędzie SETALL wykonuje rollback przez IPC_RMID.
 */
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

/**
 * Pobiera identyfikator istniejącego zestawu semaforów projektu.
 */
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

/**
 * Usuwa zestaw semaforów (IPC_RMID); ignoruje EIDRM/EINVAL.
 */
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

/**
 * Wykonuje pojedynczą operację semop() na semaforze sem_num o zmianie delta.
 * Gdy retry_eintr != 0, automatycznie ponawia operację po przerwaniu sygnałem (EINTR).
 * W razie błędu zwraca -1 i pozostawia ustawione errno dla wywołującego.
 */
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

/** Zajmuje muteks semaforowy z flagą SEM_UNDO i ponawianiem przy EINTR. */
int ipc_sem_lock(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, -1, SEM_UNDO, 1);
}

/** Zwalnia muteks semaforowy z flagą SEM_UNDO i ponawianiem przy EINTR. */
int ipc_sem_unlock(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, 1, SEM_UNDO, 1);
}

/** Czeka blokująco na semaforze zliczającym/zdarzeniowym (bez SEM_UNDO, ponawia po EINTR). */
int ipc_sem_wait(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, -1, 0, 1);
}

/** Czeka na semaforze zdarzeniowym, przerywając natychmiast na EINTR (bez retry). */
int ipc_sem_wait_intr(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, -1, 0, 0);
}

/** Sygnalizuje semafor zliczający/zdarzeniowy (delta=+1, bez SEM_UNDO). */
int ipc_sem_post(int sem_id, unsigned short sem_num) {
    return ipc_sem_op(sem_id, sem_num, 1, 0, 1);
}

/**
 * Tworzy nową kolejkę komunikatów System V (IPC_CREAT | IPC_EXCL | METRO_IPC_PERMS).
 */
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

/**
 * Pobiera identyfikator istniejącej kolejki komunikatów dla podanego proj_id.
 */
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

/**
 * Usuwa kolejkę komunikatów (IPC_RMID) i ustawia *msg_id = -1; ignoruje EIDRM/EINVAL.
 */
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

/**
 * Wysyła komunikat przez msgsnd(). Gdy retry_eintr != 0, ponawia po EINTR.
 * Pozostawia errno wywołującemu (np. EAGAIN przy IPC_NOWAIT lub EIDRM).
 */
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

/**
 * Odbiera komunikat przez msgrcv() (dla msg_type < 0 realizuje wybór priorytetowy).
 * Gdy retry_eintr != 0, ponawia po EINTR. Pozostawia errno wywołującemu (np. ENOMSG).
 */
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

/**
 * Tworzy komplet zasobów IPC (SHM, semafory, kolejka biletów i kolejka wsiadania)
 * oraz kopiuje konfigurację do StationShm. Przy dowolnym błędzie sprząta utworzone obiekty.
 */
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

/**
 * Podłącza proces potomny do wszystkich istniejących zasobów IPC projektu.
 * W przypadku częściowego błędu odłącza już uzyskane uchwyty.
 */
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

/**
 * Odłącza pamięć dzieloną i zeruje lokalne deskryptory bez usuwania obiektów w jądrze.
 */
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

/**
 * Usuwa wszystkie obiekty IPC utworzone przez proces główny (SHM, semafory, obie kolejki).
 */
void ipc_destroy_all(MetroIpc *ipc) {
    if (ipc == NULL) {
        return;
    }
    ipc_shm_destroy(ipc);
    ipc_sem_destroy(ipc);
    ipc_msg_destroy(&ipc->msg_ticket_id);
    ipc_msg_destroy(&ipc->msg_board_id);
}
