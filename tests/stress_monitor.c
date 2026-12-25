#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "metro.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static void sleep_ms(int ms) {
    struct timespec req = { ms / 1000, (long)(ms % 1000) * 1000000L };
    struct timespec rem;
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }
}

int main(void) {
    MetroIpc ipc;
    int attached = 0;
    for (int waited = 0; waited <= 5000; waited += 50) {
        if (ipc_attach_all(&ipc) == 0) {
            attached = 1;
            break;
        }
        sleep_ms(50);
    }
    if (!attached) {
        metro_error_msg("stress_monitor: nie udalo sie podlaczyc do IPC w 5s.");
        return EXIT_FAILURE;
    }

    SimConfig cfg;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }
    cfg = ipc.shm->cfg;
    (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);

    int samples = 0;
    int violations = 0;
    int max_on_board = 0;
    int max_bikes = 0;
    int max_active = 0;
    int last_spawned = 0;
    int last_boarded = 0;
    int last_delivered = 0;
    int last_rejected = 0;
    int last_trips = 0;

    for (;;) {
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno == EIDRM || errno == EINVAL) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        int running = ipc.shm->simulation_running;
        int on_board = ipc.shm->passengers_on_board;
        int bikes = ipc.shm->bikes_on_board;
        int active = ipc.shm->active_passengers;
        int cur = ipc.shm->current_train_idx;
        int b0 = ipc.shm->entrances_busy[0];
        int b1 = ipc.shm->entrances_busy[1];
        int b2 = ipc.shm->entrances_busy[2];

        last_spawned = ipc.shm->passengers_spawned;
        last_boarded = ipc.shm->passengers_boarded;
        last_delivered = ipc.shm->passengers_delivered;
        last_rejected = ipc.shm->passengers_rejected;

        int trips = 0;
        for (int i = 0; i < cfg.num_trains && i < METRO_MAX_TRAINS; ++i) {
            trips += ipc.shm->trains[i].trips_completed;
        }
        last_trips = trips;

        if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            break;
        }

        samples++;
        if (on_board > max_on_board) {
            max_on_board = on_board;
        }
        if (bikes > max_bikes) {
            max_bikes = bikes;
        }
        if (active > max_active) {
            max_active = active;
        }

        if (on_board < 0 || on_board > cfg.train_capacity_p) {
            fprintf(stderr, "[VIOLATION] passengers_on_board=%d (P=%d)\n",
                    on_board, cfg.train_capacity_p);
            violations++;
        }
        if (bikes < 0 || bikes > cfg.bike_capacity_r) {
            fprintf(stderr, "[VIOLATION] bikes_on_board=%d (R=%d)\n",
                    bikes, cfg.bike_capacity_r);
            violations++;
        }
        if (active < 0 || active > cfg.max_concurrent_proc) {
            fprintf(stderr, "[VIOLATION] active_passengers=%d (C=%d)\n",
                    active, cfg.max_concurrent_proc);
            violations++;
        }
        if (b0 < 0 || b1 < 0 || b2 < 0) {
            fprintf(stderr, "[VIOLATION] entrances_busy=(%d,%d,%d)\n",
                    b0, b1, b2);
            violations++;
        }
        if (cur < -1 || cur >= cfg.num_trains) {
            fprintf(stderr, "[VIOLATION] current_train_idx=%d (N=%d)\n",
                    cur, cfg.num_trains);
            violations++;
        }

        if (!running) {
            break;
        }
        sleep_ms(20);
    }

    printf("MONITOR: samples=%d violations=%d peak_P=%d/%d peak_R=%d/%d "
           "peak_C=%d/%d trips=%d last=(spawn=%d board=%d deliv=%d rej=%d)\n",
           samples, violations, max_on_board, cfg.train_capacity_p,
           max_bikes, cfg.bike_capacity_r, max_active, cfg.max_concurrent_proc,
           last_trips, last_spawned, last_boarded, last_delivered, last_rejected);

    ipc_detach_all(&ipc);
    return (samples > 0 && violations == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
