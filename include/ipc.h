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

#endif /* IPC_H */
