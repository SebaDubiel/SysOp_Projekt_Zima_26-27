#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file boarding.c
 * @brief Współdzielona warstwa wsiadania: walidacja żądań, wybór najkrótszej
 *        kolejki wejścia (0/1 bagaż, 2 rower), priorytetowy odbiór VIP z msg_board_id,
 *        atomowa wysyłka BoardReqMsg (IPC_NOWAIT pod SEM_SHM_MUTEX) oraz przejście
 *        przez próg chroniony semaforem wejścia z budzeniem maszynisty (SEM_TRAIN_DEPART).
 */

#include "boarding.h"
#include "ipc.h"

#include <errno.h>
#include <stddef.h>
#include <time.h>

/**
 * Aktualizuje liczniki kolejek wejściowych i oczekujących na peronie A/B/VIP
 * o delta (+1 lub -1, z zabezpieczeniem przed zejściem poniżej 0).
 * Uwaga: liczniki kolejek zliczają zgłoszenia (procesy/grupy), nie seats_needed.
 * Wymaga trzymania SEM_SHM_MUTEX.
 */
static void update_wait_counters_locked(StationShm *shm,const BoardReqMsg *req, int delta) {
    int idx = req->entrance_idx;
    if (idx >= 0 && idx < METRO_NUM_ENTRANCES) {
        shm->entrance_queue[idx] += delta;
        if (shm->entrance_queue[idx] < 0) {
            shm->entrance_queue[idx] = 0;
        }
    }

    if (req->direction == DIR_A) {
        shm->waiting_platform_a += delta;
        if (shm->waiting_platform_a < 0) {
            shm->waiting_platform_a = 0;
        }
        if (req->has_bike) {
            shm->waiting_bikes_a += delta;
            if (shm->waiting_bikes_a < 0) {
                shm->waiting_bikes_a = 0;
            }
        }
    } else if (req->direction == DIR_B) {
        shm->waiting_platform_b += delta;
        if (shm->waiting_platform_b < 0) {
            shm->waiting_platform_b = 0;
        }
        if (req->has_bike) {
            shm->waiting_bikes_b += delta;
            if (shm->waiting_bikes_b < 0) {
                shm->waiting_bikes_b = 0;
            }
        }
    }

    if (req->is_vip) {
        shm->vip_waiting_train += delta;
        if (shm->vip_waiting_train < 0) {
            shm->vip_waiting_train = 0;
        }
    }
}

/** Bezpiecznie aktualizuje liczniki oczekiwania pod blokadą SEM_SHM_MUTEX. */
static int update_wait_counters(int sem_id, StationShm *shm, const BoardReqMsg *req, int delta) {
    if (ipc_sem_lock(sem_id, SEM_SHM_MUTEX) == -1) {
        return -1;
    }
    update_wait_counters_locked(shm, req, delta);
    if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1) {
        return -1;
    }
    return 0;
}

/** Zwraca tekstową nazwę kodu wyniku wsiadania. */
const char *boarding_reason_str(int reason) {
    switch (reason) {
        case BOARD_OK:
            return "OK";
        case BOARD_ERR_NO_TICKET:
            return "BRAK_BILETU";
        case BOARD_ERR_WRONG_DIR:
            return "ZLY_KIERUNEK";
        case BOARD_ERR_NO_SPACE:
            return "BRAK_MIEJSC";
        case BOARD_ERR_CLOSED:
            return "STACJA_ZAMKNIETA";
        case BOARD_ERR_DEPARTING:
            return "ODJAZD_SKLADU";
        case BOARD_ERR_INVALID:
            return "BLEDNE_ZADANIE";
        default:
            return "NIEZNANY";
    }
}

/** Mapuje numer wejścia (0, 1, 2) na odpowiedni indeks semafora. */
int boarding_entrance_sem_index(int entrance_idx) {
    switch (entrance_idx) {
        case METRO_ENTRANCE_BAG_1:
            return SEM_ENTRANCE_0;
        case METRO_ENTRANCE_BAG_2:
            return SEM_ENTRANCE_1;
        case METRO_ENTRANCE_BIKE:
            return SEM_ENTRANCE_2;
        default:
            return -1;
    }
}

/**
 * Waliduje poprawność pól BoardReqMsg oraz regułę przypisania wejść:
 * rower wyłącznie przez wejście nr 2 (METRO_ENTRANCE_BIKE), bagaż przez 0 lub 1.
 */
int boarding_validate_request(const BoardReqMsg *req) {
    if (req == NULL) {
        return -1;
    }
    if (req->passenger_pid <= 0) {
        return -1;
    }
    if (req->direction != DIR_A && req->direction != DIR_B) {
        return -1;
    }
    if (req->seats_needed != 1 && req->seats_needed != 2) {
        return -1;
    }
    if (req->has_bike != 0 && req->has_bike != 1) {
        return -1;
    }
    if (req->is_vip != 0 && req->is_vip != 1) {
        return -1;
    }
    if (req->entrance_idx < 0 || req->entrance_idx >= METRO_NUM_ENTRANCES) {
        return -1;
    }
    /* Rower wyłącznie przez wejście nr 3, bagaż podręczny przez 1 lub 2. */
    if (req->has_bike == 1 && req->entrance_idx != METRO_ENTRANCE_BIKE) {
        return -1;
    }
    if (req->has_bike == 0 && req->entrance_idx == METRO_ENTRANCE_BIKE) {
        return -1;
    }
    return 0;
}

/**
 * Odbiera żądanie wsiadania z bezwzględnym priorytetem VIP (bez busy waiting).
 * Dwustopniowy odbiór jest konieczny, ponieważ w System V msgrcv(-M) zwraca
 * najniższy mtype <= M (STD=3 miałby wyższy priorytet niż VIP=4):
 * 1) Nieblokująco (IPC_NOWAIT) sprawdza mtype == MSG_BOARD_REQ_VIP.
 * 2) Przy ENOMSG blokująco czeka na dowolne żądanie (mtype <= MSG_BOARD_REQ_VIP).
 */
int boarding_recv_request_vip_first(int msg_id, BoardReqMsg *req) {
    if (msg_id < 0 || req == NULL) {
        errno = EINVAL;
        return -1;
    }

    /* 1. Nieblokujące sprawdzenie kolejki VIP (mtype = MSG_BOARD_REQ_VIP). */
    ssize_t n = ipc_msg_recv(msg_id, req, BOARD_REQ_SIZE,
                             MSG_BOARD_REQ_VIP, IPC_NOWAIT, 0);
    if (n >= 0) {
        return 0;
    }
    if (errno != ENOMSG) {
        return -1;
    }

    /* 2. Brak VIP -> blokujące oczekiwanie na mtype <= 4 (STD=3 lub VIP=4). */
    n = ipc_msg_recv(msg_id, req, BOARD_REQ_SIZE,
                     -MSG_BOARD_REQ_VIP, 0, 0);
    return (n >= 0) ? 0 : -1;
}

/** Odsyła odpowiedź BoardRespMsg adresowaną do konkretnego PID-u pasażera. */
int boarding_send_response(int msg_id, pid_t passenger_pid, const BoardRespMsg *resp) {
    if (msg_id < 0 || passenger_pid <= 0 || resp == NULL) {
        errno = EINVAL;
        return -1;
    }

    BoardRespMsg out = *resp;
    out.mtype = METRO_MSG_RESP_OFFSET + (long)passenger_pid;
    return ipc_msg_send(msg_id, &out, BOARD_RESP_SIZE, 0, 1);
}

/**
 * Wybiera wejście dla pasażera:
 * - z rowerem -> zawsze wejście rowerowe (METRO_ENTRANCE_BIKE = 2),
 * - bez roweru -> wejście bagażowe 0 lub 1 o mniejszym obciążeniu
 *   (entrance_queue[i] + entrances_busy[i]) pod SEM_SHM_MUTEX.
 */
int boarding_choose_entrance(int sem_id, StationShm *shm, int has_bike, int *out_entrance_idx) {
    if (sem_id < 0 || shm == NULL || out_entrance_idx == NULL ||
        (has_bike != 0 && has_bike != 1)) {
        errno = EINVAL;
        return -1;
    }

    if (has_bike == 1) {
        *out_entrance_idx = METRO_ENTRANCE_BIKE;
        return 0;
    }

    if (ipc_sem_lock(sem_id, SEM_SHM_MUTEX) == -1) {
        return -1;
    }

    int load_0 = shm->entrance_queue[METRO_ENTRANCE_BAG_1] +
                 shm->entrances_busy[METRO_ENTRANCE_BAG_1];
    int load_1 = shm->entrance_queue[METRO_ENTRANCE_BAG_2] +
                 shm->entrances_busy[METRO_ENTRANCE_BAG_2];
    *out_entrance_idx = (load_1 < load_0) ? METRO_ENTRANCE_BAG_2
                                          : METRO_ENTRANCE_BAG_1;

    if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1) {
        return -1;
    }
    return 0;
}

/**
 * Atomowo wysyła BoardReqMsg i oczekuje na odpowiedź BoardRespMsg dla własnego PID-u.
 *
 * Pseudokod (zamknięcie wyścigu z ostatnim kończącym się składem):
 *   pętla:
 *       lock(SEM_SHM_MUTEX)
 *       jeśli trains_active <= 0:
 *           passengers_rejected += seats_needed; unlock; zwróć BOARD_ERR_CLOSED
 *       jeśli msgsnd(IPC_NOWAIT) == 0:
 *           update_wait_counters_locked(+1); unlock; wyjdź z pętli
 *       unlock(SEM_SHM_MUTEX)
 *       jeśli errno == EAGAIN: odczekaj 10 ms (nanosleep) i ponów
 *       w przeciwnym razie: zwróć -1 z zachowanym errno
 *   msgrcv(odpowiedź dla METRO_MSG_RESP_OFFSET + passenger_pid)
 *   update_wait_counters(-1) (również przy błędzie / EINTR)
 */
int boarding_request_train(int msg_id, int sem_id, StationShm *shm,
                           const BoardReqMsg *req, BoardRespMsg *resp) {
    if (msg_id < 0 || sem_id < 0 || shm == NULL || req == NULL || resp == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (boarding_validate_request(req) == -1) {
        errno = EINVAL;
        return -1;
    }

    BoardReqMsg out = *req;
    out.mtype = req->is_vip ? MSG_BOARD_REQ_VIP : MSG_BOARD_REQ;

    /* Wysyłka pod SEM_SHM_MUTEX z IPC_NOWAIT zamyka okno wyścigu z ostatnim składem. */
    for (;;) {
        if (ipc_sem_lock(sem_id, SEM_SHM_MUTEX) == -1) {
            return -1;
        }

        if (shm->trains_active <= 0) {
            shm->passengers_rejected += (out.seats_needed == 2) ? 2 : 1;
            if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1 &&
                errno != EIDRM && errno != EINVAL) {
                return -1;
            }
            resp->mtype = 0;
            resp->boarded = 0;
            resp->train_id = -1;
            resp->reject_reason = BOARD_ERR_CLOSED;
            return 0;
        }

        if (ipc_msg_send(msg_id, &out, BOARD_REQ_SIZE, IPC_NOWAIT, 0) == 0) {
            update_wait_counters_locked(shm, &out, 1);
            if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1) {
                return -1;
            }
            break;
        }

        int send_errno = errno;
        if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            return -1;
        }
        if (send_errno == EINTR) {
            errno = EINTR;
            return -1;
        }
        if (send_errno == EAGAIN) {
            struct timespec ts = { 0, 10000000L }; /* 10 ms bez busy waiting */
            if (nanosleep(&ts, NULL) == -1 && errno == EINTR) {
                return -1;
            }
            continue;
        }
        errno = send_errno;
        return -1;
    }

    ssize_t n = ipc_msg_recv(msg_id, resp, BOARD_RESP_SIZE,
                             METRO_MSG_RESP_OFFSET + (long)out.passenger_pid,
                             0, 0);
    int saved_errno = errno;
    (void)update_wait_counters(sem_id, shm, &out, -1);

    if (n < 0) {
        errno = saved_errno;
        return -1;
    }
    return 0;
}

/**
 * Symuluje przejście przez jedno z 3 wejść (SEM_ENTRANCE_0..2, z SEM_UNDO):
 * zajmuje semafor wejścia, śpi cross_ms (wznawiając po EINTR), zwalnia semafor,
 * dekrementuje entrances_busy[entrance_idx], a gdy wejścia opustoszały podczas
 * TRAIN_DEPARTING — budzi czekającego maszynistę przez SEM_TRAIN_DEPART.
 */
int boarding_cross_entrance(int sem_id, StationShm *shm, int entrance_idx, int cross_ms) {
    int sem_idx = boarding_entrance_sem_index(entrance_idx);
    if (sem_id < 0 || shm == NULL || sem_idx < 0 || cross_ms < 0) {
        errno = EINVAL;
        return -1;
    }

    if (ipc_sem_lock(sem_id, (unsigned short)sem_idx) == -1) {
        return -1;
    }

    if (cross_ms > 0) {
        struct timespec req;
        struct timespec rem;
        req.tv_sec = cross_ms / 1000;
        req.tv_nsec = (long)(cross_ms % 1000) * 1000000L;
        while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
            req = rem;
        }
    }

    int rc = 0;
    int saved_errno = 0;
    if (ipc_sem_unlock(sem_id, (unsigned short)sem_idx) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        rc = -1;
        saved_errno = errno;
    }

    int should_wake_driver = 0;
    if (ipc_sem_lock(sem_id, SEM_SHM_MUTEX) == 0) {
        if (shm->entrances_busy[entrance_idx] > 0) {
            shm->entrances_busy[entrance_idx]--;
        }
        int total_busy = 0;
        for (int i = 0; i < METRO_NUM_ENTRANCES; ++i) {
            total_busy += shm->entrances_busy[i];
        }
        int cur = shm->current_train_idx;
        if (total_busy == 0 && cur >= 0 && cur < METRO_MAX_TRAINS &&
            shm->trains[cur].state == TRAIN_DEPARTING) {
            should_wake_driver = 1;
        }
        if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL && rc == 0) {
            rc = -1;
            saved_errno = errno;
        }
    } else if (errno != EIDRM && errno != EINVAL && rc == 0) {
        rc = -1;
        saved_errno = errno;
    }

    if (should_wake_driver) {
        if (ipc_sem_post(sem_id, SEM_TRAIN_DEPART) == -1 &&
            errno != EIDRM && errno != EINVAL && rc == 0) {
            rc = -1;
            saved_errno = errno;
        }
    }

    if (rc == -1) {
        errno = saved_errno;
    }
    return rc;
}
