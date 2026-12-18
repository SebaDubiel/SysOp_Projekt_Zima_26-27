#ifndef IPC_H
#define IPC_H

#include "metro.h"

#include <stddef.h>

/**
 * Zbiorczy uchwyt do wszystkich zasobów IPC System V wykorzystywanych
 * przez procesy symulacji metra.
 */
typedef struct {
    int shm_id;         /**< Pamięć dzielona (StationShm) */
    int sem_id;         /**< Zestaw semaforów (SEM_COUNT) */
    int msg_ticket_id;  /**< Kolejka komunikatów pasażer <-> kasa */
    int msg_board_id;   /**< Kolejka komunikatów pasażer <-> maszynista */
    StationShm *shm;    /**< Adres dołączonego segmentu pamięci dzielonej */
} MetroIpc;

/** Zeruje uchwyt (ID = -1, shm = NULL) przed inicjalizacją lub dołączeniem. */
void ipc_reset(MetroIpc *ipc);

/**
 * Tworzy nowy segment pamięci dzielonej StationShm (IPC_CREAT | IPC_EXCL | 0600),
 * dołącza go i zeruje zawartość. Zwraca 0 lub -1 przy błędzie.
 */
int ipc_shm_create(MetroIpc *ipc);

/** Dołącza istniejący segment pamięci dzielonej w procesie potomnym. */
int ipc_shm_attach_existing(MetroIpc *ipc);

/** Odłącza segment pamięci dzielonej od przestrzeni adresowej procesu. */
void ipc_shm_detach(MetroIpc *ipc);

/** Odłącza i usuwa segment pamięci dzielonej (wywołuje wyłącznie proces metro). */
void ipc_shm_destroy(MetroIpc *ipc);

/**
 * Tworzy zestaw SEM_COUNT semaforów (0600) i inicjalizuje je atomowo przez SETALL
 * (SEM_STATION_CAPACITY = max_concurrent). Zwraca 0 lub -1 przy błędzie.
 */
int ipc_sem_create(MetroIpc *ipc, int max_concurrent);

/** Dołącza istniejący zestaw semaforów w procesie potomnym. */
int ipc_sem_attach_existing(MetroIpc *ipc);

/** Usuwa zestaw semaforów (wywołuje wyłącznie proces metro). */
void ipc_sem_destroy(MetroIpc *ipc);

/**
 * Bazowa operacja semop(). Jeśli retry_eintr != 0, ponawia po EINTR.
 * Zwraca 0 przy sukcesie lub -1 przy błędzie (zachowuje errno).
 */
int ipc_sem_op(int sem_id, unsigned short sem_num, short delta, short flags,
               int retry_eintr);

/** Opuszcza semafor muteksu/zasobu z flagą SEM_UNDO (ponawia po EINTR). */
int ipc_sem_lock(int sem_id, unsigned short sem_num);

/** Podnosi semafor muteksu/zasobu z flagą SEM_UNDO (ponawia po EINTR). */
int ipc_sem_unlock(int sem_id, unsigned short sem_num);

/** Opuszcza semafor zdarzeniowy bez SEM_UNDO (ponawia po EINTR). */
int ipc_sem_wait(int sem_id, unsigned short sem_num);

/** Opuszcza semafor zdarzeniowy; zwraca -1 (errno=EINTR) przy sygnale. */
int ipc_sem_wait_intr(int sem_id, unsigned short sem_num);

/** Podnosi semafor zdarzeniowy bez SEM_UNDO (ponawia po EINTR). */
int ipc_sem_post(int sem_id, unsigned short sem_num);

#endif /* IPC_H */
