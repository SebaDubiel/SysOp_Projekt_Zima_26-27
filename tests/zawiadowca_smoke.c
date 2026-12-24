#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "boarding.h"
#include "common.h"
#include "ipc.h"
#include "metro.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int g_passed = 0;
static int g_failed = 0;

static void check(int cond, const char *label) {
    if (cond) {
        printf("[OK]   %s\n", label);
        g_passed++;
    } else {
        printf("[FAIL] %s\n", label);
        g_failed++;
    }
}

static void sleep_ms(int ms) {
    struct timespec req = { ms / 1000, (long)(ms % 1000) * 1000000L };
    struct timespec rem;
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }
}

static int wait_for_boarding_train(const MetroIpc *ipc, int timeout_ms,
                                   int *out_idx, MetroDirection *out_dir,
                                   int *out_trips) {
    int waited = 0;
    while (waited <= timeout_ms) {
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            int cur = ipc->shm->current_train_idx;
            if (cur >= 0 && cur < METRO_MAX_TRAINS &&
                ipc->shm->trains[cur].state == TRAIN_BOARDING) {
                *out_idx = cur;
                *out_dir = ipc->shm->current_dir;
                *out_trips = ipc->shm->trains[cur].trips_completed;
                (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
                return 0;
            }
            (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
        }
        sleep_ms(50);
        waited += 50;
    }
    return -1;
}

static int board_one_passenger(const MetroIpc *ipc, MetroDirection dir,
                               int ticket_id) {
    int ent = -1;
    if (boarding_choose_entrance(ipc->sem_id, ipc->shm, 0, &ent) == -1) {
        return -1;
    }

    BoardReqMsg req;
    memset(&req, 0, sizeof(req));
    req.passenger_pid = getpid();
    req.ticket_id = ticket_id;
    req.direction = dir;
    req.seats_needed = 1;
    req.entrance_idx = ent;

    BoardRespMsg resp;
    if (boarding_request_train(ipc->msg_board_id, ipc->sem_id, ipc->shm,
                               &req, &resp) == -1 || resp.boarded != 1) {
        return -1;
    }

    return boarding_cross_entrance(ipc->sem_id, ipc->shm, ent, 20);
}

int main(void) {
    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        metro_error_msg("Uruchom najpierw ./bin/metro -n 2 -p 4 -r 1 -t 15 -x w pierwszym terminalu.");
        return EXIT_FAILURE;
    }

    pid_t zaw_pid = -1;
    pid_t train_pids[METRO_MAX_TRAINS];
    int num_trains = 0;
    int max_trip = 0;
    int prev_delivered = 0;

    /* Poczekaj krotko na rejestracje PID-ow zawiadowcy i maszynistow. */
    int ready = 0;
    for (int waited = 0; waited <= 5000; waited += 50) {
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            zaw_pid = ipc.shm->pid_zawiadowca;
            num_trains = ipc.shm->cfg.num_trains;
            if (num_trains > METRO_MAX_TRAINS) {
                num_trains = METRO_MAX_TRAINS;
            }
            int all_trains_up = 1;
            for (int i = 0; i < num_trains; ++i) {
                train_pids[i] = ipc.shm->trains[i].pid;
                if (train_pids[i] <= 0) {
                    all_trains_up = 0;
                }
            }
            max_trip = (ipc.shm->cfg.trip_a_max_sec > ipc.shm->cfg.trip_b_max_sec)
                           ? ipc.shm->cfg.trip_a_max_sec
                           : ipc.shm->cfg.trip_b_max_sec;
            prev_delivered = ipc.shm->passengers_delivered;
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);

            if (zaw_pid > 0 && all_trains_up) {
                ready = 1;
                break;
            }
        }
        sleep_ms(50);
    }

    check(ready, "Rejestracja PID zawiadowcy i wszystkich maszynistow w SHM");
    if (!ready) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    int t1_idx = -1;
    MetroDirection t1_dir = DIR_A;
    int t1_trips_before = 0;
    int found = (wait_for_boarding_train(&ipc, 10000,
                                         &t1_idx, &t1_dir, &t1_trips_before) == 0);
    check(found, "Wykryto sklad stojacy przy peronie");
    if (!found) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    int boarded = (board_one_passenger(&ipc, t1_dir, 701) == 0);
    check(boarded, "Wsiadl 1 pasazer (niepelny sklad przed SIGUSR1)");

    /* Test 1: SIGUSR1 wyslany do zawiadowcy wymusza odjazd skladu. */
    check(kill(zaw_pid, METRO_SIG_FORCE_DEPART) == 0,
          "Wyslanie SIGUSR1 do zawiadowcy");

    int departed = 0;
    int busy_after = -1;
    for (int waited = 0; waited <= 5000; waited += 50) {
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            if (ipc.shm->trains[t1_idx].state == TRAIN_IN_TRANSIT ||
                ipc.shm->trains[t1_idx].trips_completed > t1_trips_before) {
                departed = 1;
                busy_after = ipc.shm->entrances_busy[0] +
                             ipc.shm->entrances_busy[1] +
                             ipc.shm->entrances_busy[2];
                (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
                break;
            }
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        }
        sleep_ms(50);
    }
    check(departed && busy_after == 0,
          "SIGUSR1 -> zawiadowca: niepelny sklad odjechal z pustymi wejsciami (0)");
    check(kill(zaw_pid, 0) == 0,
          "Zawiadowca pozostaje aktywny po SIGUSR1");

    /* Poczekaj az sklad #t1 dowiezie pasazera. */
    int delivered = 0;
    for (int waited = 0; waited <= (max_trip + 5) * 1000; waited += 100) {
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            if (ipc.shm->passengers_delivered >= prev_delivered + 1) {
                delivered = 1;
                (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
                break;
            }
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        }
        sleep_ms(100);
    }
    check(delivered, "Pasazer z niepelnego skladu zostal dostarczony");

    /* Test 2: SIGUSR2 wyslany do zawiadowcy zamyka stacje i wygasza sklady. */
    check(kill(zaw_pid, METRO_SIG_CLOSE_STATION) == 0,
          "Wyslanie SIGUSR2 do zawiadowcy");

    int saw_closed = 0;
    int all_trains_exited = 0;
    int close_timeout = (max_trip + 8) * 1000;

    for (int waited = 0; waited <= close_timeout; waited += 100) {
        if (!saw_closed) {
            if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
                if (ipc.shm->station_open == 0) {
                    saw_closed = 1;
                }
                (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
            } else if (errno == EIDRM || errno == EINVAL) {
                saw_closed = 1;
            }
        }

        int alive = 0;
        for (int i = 0; i < num_trains; ++i) {
            if (kill(train_pids[i], 0) == 0 || errno != ESRCH) {
                alive++;
            }
        }
        if (saw_closed && alive == 0) {
            all_trains_exited = 1;
            break;
        }
        sleep_ms(100);
    }

    check(saw_closed, "SIGUSR2 -> zawiadowca ustawil station_open=0");
    check(all_trains_exited,
          "SIGUSR2 -> wszystkie sklady zakonczyly prace po kursach");

    printf("Wynik: %d OK, %d FAIL\n", g_passed, g_failed);
    ipc_detach_all(&ipc);
    return (g_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
