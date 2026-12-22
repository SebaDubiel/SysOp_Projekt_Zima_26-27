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
#include <sys/ipc.h>
#include <sys/msg.h>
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
    if (ms <= 0) {
        return;
    }
    struct timespec req;
    struct timespec rem;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }
}

static void test_vip_priority_isolated(void) {
    int tmp_q = msgget(IPC_PRIVATE, IPC_CREAT | METRO_IPC_PERMS);
    if (tmp_q == -1) {
        perror("msgget(IPC_PRIVATE)");
        check(0, "VIP priorytet: utworzenie tymczasowej kolejki");
        return;
    }

    BoardReqMsg std_req;
    memset(&std_req, 0, sizeof(std_req));
    std_req.mtype = MSG_BOARD_REQ;
    std_req.passenger_pid = 1001;
    std_req.ticket_id = 10;
    std_req.direction = DIR_A;
    std_req.seats_needed = 1;
    std_req.entrance_idx = METRO_ENTRANCE_BAG_1;

    BoardReqMsg vip_req = std_req;
    vip_req.mtype = MSG_BOARD_REQ_VIP;
    vip_req.passenger_pid = 1002;
    vip_req.ticket_id = 11;
    vip_req.is_vip = 1;

    int ok_send = (ipc_msg_send(tmp_q, &std_req, BOARD_REQ_SIZE, 0, 1) == 0) &&
                  (ipc_msg_send(tmp_q, &vip_req, BOARD_REQ_SIZE, 0, 1) == 0);

    BoardReqMsg first;
    BoardReqMsg second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));

    int ok_recv = ok_send &&
                  (boarding_recv_request_vip_first(tmp_q, &first) == 0) &&
                  (boarding_recv_request_vip_first(tmp_q, &second) == 0);

    check(ok_recv && first.passenger_pid == 1002 &&
              second.passenger_pid == 1001,
          "VIP priorytet: boarding_recv_request_vip_first odbiera VIP przed STD");

    if (msgctl(tmp_q, IPC_RMID, NULL) == -1) {
        perror("msgctl(IPC_RMID tmp_q)");
    }
}

static int wait_for_boarding_train(const MetroIpc *ipc, int avoid_idx,
                                   int prev_trips, int timeout_ms,
                                   int *out_idx, MetroDirection *out_dir,
                                   pid_t *out_pid) {
    int waited = 0;
    while (waited <= timeout_ms) {
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            int cur = ipc->shm->current_train_idx;
            if (cur >= 0 && cur < METRO_MAX_TRAINS &&
                ipc->shm->trains[cur].state == TRAIN_BOARDING) {
                int fresh = (avoid_idx < 0) || (cur != avoid_idx) ||
                            (ipc->shm->trains[cur].trips_completed > prev_trips);
                if (fresh) {
                    *out_idx = cur;
                    *out_dir = ipc->shm->current_dir;
                    *out_pid = ipc->shm->trains[cur].pid;
                    (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
                    return 0;
                }
            }
            (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
        }
        sleep_ms(50);
        waited += 50;
    }
    return -1;
}

static int send_req(const MetroIpc *ipc, int ticket_id, MetroDirection dir,
                    int seats, int has_bike, int is_vip, int cross_ms,
                    BoardRespMsg *resp) {
    int ent = -1;
    if (boarding_choose_entrance(ipc->sem_id, ipc->shm, has_bike, &ent) == -1) {
        return -1;
    }

    BoardReqMsg req;
    memset(&req, 0, sizeof(req));
    req.passenger_pid = getpid();
    req.ticket_id = ticket_id;
    req.direction = dir;
    req.seats_needed = seats;
    req.has_bike = has_bike;
    req.is_vip = is_vip;
    req.entrance_idx = ent;

    if (boarding_request_train(ipc->msg_board_id, ipc->sem_id, ipc->shm,
                               &req, resp) == -1) {
        return -1;
    }

    if (resp->boarded == 1) {
        if (boarding_cross_entrance(ipc->sem_id, ipc->shm, ent, cross_ms) == -1) {
            return -1;
        }
    }
    return 0;
}

int main(int argc, char *argv[]) {
    int test_close = (argc == 2 && strcmp(argv[1], "--close") == 0);
    if (argc > 2 || (argc == 2 && !test_close)) {
        metro_error_msg("Użycie: %s [--close]", argv[0]);
        return EXIT_FAILURE;
    }

    /* 1. Izolowany test kolejności VIP (działa zawsze niezależnie od stanu stacji). */
    test_vip_priority_isolated();

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        return EXIT_FAILURE;
    }

    SimConfig cfg;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }
    cfg = ipc.shm->cfg;
    (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);

    printf("Podlaczono do stacji: N=%d, P=%d, R=%d, T=%ds\n",
           cfg.num_trains, cfg.train_capacity_p,
           cfg.bike_capacity_r, cfg.depart_interval_sec);

    int max_trip = (cfg.trip_a_max_sec > cfg.trip_b_max_sec)
                       ? cfg.trip_a_max_sec
                       : cfg.trip_b_max_sec;
    int wait_ms = (max_trip + 5) * 1000;

    int t1_idx = -1;
    MetroDirection t1_dir = DIR_A;
    pid_t t1_pid = -1;
    if (wait_for_boarding_train(&ipc, -1, 0, wait_ms,
                                &t1_idx, &t1_dir, &t1_pid) == -1) {
        check(0, "Znaleziono sklad stojacy na peronie");
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    int t1_trips_before = 0;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
        t1_trips_before = ipc.shm->trains[t1_idx].trips_completed;
        (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
    }

    BoardRespMsg resp;

    /* 2. Brak biletu. */
    int rc = send_req(&ipc, 0, t1_dir, 1, 0, 0, 15, &resp);
    check(rc == 0 && resp.boarded == 0 &&
              resp.reject_reason == BOARD_ERR_NO_TICKET,
          "Odmowa dla pasazera bez biletu (BOARD_ERR_NO_TICKET)");

    /* 3. Zły kierunek. */
    MetroDirection wrong_dir = (t1_dir == DIR_A) ? DIR_B : DIR_A;
    rc = send_req(&ipc, 100, wrong_dir, 1, 0, 0, 15, &resp);
    check(rc == 0 && resp.boarded == 0 &&
              resp.reject_reason == BOARD_ERR_WRONG_DIR,
          "Odmowa dla zlego kierunku (BOARD_ERR_WRONG_DIR)");

    /* 4. Limit rowerów R na wejściu nr 2 (dla konfiguracji z R >= 1 i P > R). */
    if (cfg.bike_capacity_r >= 1 && cfg.train_capacity_p > cfg.bike_capacity_r) {
        int bikes_ok = 1;
        for (int i = 0; i < cfg.bike_capacity_r; ++i) {
            rc = send_req(&ipc, 200 + i, t1_dir, 1, 1, 0, 15, &resp);
            if (rc != 0 || resp.boarded != 1) {
                bikes_ok = 0;
            }
        }
        check(bikes_ok, "Wpuszczenie R pasazerow z rowerami przez wejscie nr 3");

        rc = send_req(&ipc, 299, t1_dir, 1, 1, 0, 15, &resp);
        check(rc == 0 && resp.boarded == 0 &&
                  resp.reject_reason == BOARD_ERR_NO_SPACE,
              "Odmowa dla (R+1)-go roweru (BOARD_ERR_NO_SPACE)");
    } else {
        printf("[SKIP] Test limitu rowerow wymaga R >= 1 i P > R.\n");
    }

    /* 5. Wymuszony odjazd SIGUSR1 i kontrola pustych wejść. */
    if (kill(t1_pid, METRO_SIG_FORCE_DEPART) == -1) {
        perror("kill(METRO_SIG_FORCE_DEPART)");
    }

    int departed = 0;
    int busy_after = -1;
    int waited = 0;
    while (waited <= 5000) {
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
        waited += 50;
    }
    check(departed && busy_after == 0,
          "SIGUSR1: odjazd niepelnego skladu z pustymi wejsciami (0)");

    /* 6. Drugi (lub kolejny) skład: opiekun + dziecko (2 miejsca), VIP i limit P. */
    int t2_idx = -1;
    MetroDirection t2_dir = DIR_A;
    pid_t t2_pid = -1;
    if (wait_for_boarding_train(&ipc, t1_idx, t1_trips_before, wait_ms,
                                &t2_idx, &t2_dir, &t2_pid) == 0 &&
        cfg.train_capacity_p >= 2) {
        int fill_ok = 1;
        for (int i = 0; i < cfg.train_capacity_p - 1; ++i) {
            rc = send_req(&ipc, 300 + i, t2_dir, 1, 0, 0, 10, &resp);
            if (rc != 0 || resp.boarded != 1) {
                fill_ok = 0;
            }
        }
        check(fill_ok, "Zapelnienie skladu do P-1 miejsc");

        rc = send_req(&ipc, 400, t2_dir, 2, 0, 0, 10, &resp);
        check(rc == 0 && resp.boarded == 0 &&
                  resp.reject_reason == BOARD_ERR_NO_SPACE,
              "Odmowa dla opiekuna z dzieckiem (2 miejsca) przy 1 wolnym miejscu");

        rc = send_req(&ipc, 401, t2_dir, 1, 0, 1, 10, &resp);
        check(rc == 0 && resp.boarded == 1 && resp.reject_reason == BOARD_OK,
              "Wpuszczenie VIP na ostatnie wolne miejsce (P/P)");

        rc = send_req(&ipc, 402, t2_dir, 1, 0, 0, 10, &resp);
        check(rc == 0 && resp.boarded == 0 &&
                  resp.reject_reason == BOARD_ERR_NO_SPACE,
              "Odmowa dla nadmiarowego pasazera przy pelnym skladzie (P/P)");

        int inv_ok = 0;
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            inv_ok = (ipc.shm->passengers_on_board <= cfg.train_capacity_p &&
                      ipc.shm->bikes_on_board <= cfg.bike_capacity_r);
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        }
        check(inv_ok, "Niezmienniki pojemnosci (passengers <= P, bikes <= R)");

        /* 7. Opcjonalnie test zamkniecia stacji (SIGUSR2). */
        if (test_close) {
            if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
                ipc.shm->station_open = 0;
                (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
            }

            rc = send_req(&ipc, 500, t2_dir, 1, 0, 0, 10, &resp);
            check(rc == 0 && resp.boarded == 0 &&
                      resp.reject_reason == BOARD_ERR_CLOSED,
                  "SIGUSR2: odmowa wejscia po zamknieciu stacji (BOARD_ERR_CLOSED)");

            /* Powiadom wszystkie składy, by zakończyły pracę po rozwiezieniu osób. */
            for (int i = 0; i < cfg.num_trains; ++i) {
                pid_t pid = -1;
                if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
                    pid = ipc.shm->trains[i].pid;
                    (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
                }
                if (pid > 0) {
                    (void)kill(pid, METRO_SIG_CLOSE_STATION);
                }
            }

            int active = -1;
            int close_wait = 0;
            while (close_wait <= wait_ms + 3000) {
                if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
                    active = ipc.shm->trains_active;
                    (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
                    if (active == 0) {
                        break;
                    }
                }
                sleep_ms(100);
                close_wait += 100;
            }
            check(active == 0,
                  "SIGUSR2: wszystkie sklady zakonczyly prace po rozwiezieniu pasazerow");
        }
    } else {
        check(0, "Podstawienie kolejnego skladu do testu limitu P i duetu 2-osobowego");
    }

    printf("Wynik: %d OK, %d FAIL\n", g_passed, g_failed);
    ipc_detach_all(&ipc);
    return (g_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
