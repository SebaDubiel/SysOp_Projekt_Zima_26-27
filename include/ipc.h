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

/**
 * Tworzy nową kolejkę komunikatów (IPC_CREAT | IPC_EXCL | 0600) dla proj_id.
 * Zapisuje ID pod *out_id. Zwraca 0 lub -1 przy błędzie.
 */
int ipc_msg_create(int proj_id, int *out_id);

/** Dołącza istniejącą kolejkę komunikatów dla proj_id. */
int ipc_msg_attach_existing(int proj_id, int *out_id);

/** Usuwa kolejkę komunikatów i ustawia *msg_id = -1. */
void ipc_msg_destroy(int *msg_id);

/**
 * Wysyła komunikat do kolejki. Jeśli retry_eintr != 0, ponawia po EINTR.
 * payload_size = rozmiar struktury bez początkowego pola long mtype.
 */
int ipc_msg_send(int msg_id, const void *msg, size_t payload_size,
                 int msg_flags, int retry_eintr);

/**
 * Odbiera komunikat z kolejki. Zwraca liczbę bajtów danych lub -1 (zachowuje errno).
 */
ssize_t ipc_msg_recv(int msg_id, void *msg, size_t payload_size,
                     long msg_type, int msg_flags, int retry_eintr);

/**
 * Proces nadrzędny (metro): tworzy SHM, semafory i obie kolejki komunikatów.
 * W razie częściowego błędu sprząta już utworzone zasoby i zwraca -1.
 */
int ipc_init_all(MetroIpc *ipc, const SimConfig *cfg);

/** Proces potomny: dołącza wszystkie istniejące zasoby IPC. */
int ipc_attach_all(MetroIpc *ipc);

/** Proces potomny: odłącza pamięć dzieloną bez usuwania zasobów systemowych. */
void ipc_detach_all(MetroIpc *ipc);

/** Proces nadrzędny: odłącza SHM i usuwa wszystkie zasoby IPC z jądra. */
void ipc_destroy_all(MetroIpc *ipc);

#endif /* IPC_H */
