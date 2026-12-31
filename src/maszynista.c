#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file maszynista.c
 * @brief Proces składu metra (bin/maszynista): przejmowanie peronu, obsługa
 *        pętli załadunku z priorytetem VIP i limitami P/R, odmierzanie postoju T
 *        (ITIMER_REAL), czekanie na opróżnienie wejść (SEM_TRAIN_DEPART), kursy
 *        A/B ze zmianą kierunku oraz domykanie kolejki (drain_queue_closed()).
 */

#include "boarding.h"
#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "signals.h"

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Flagi ustawiane wyłącznie w handlerach sygnałów (async-signal-safe). */
static volatile sig_atomic_t g_depart_alarm = 0;
static volatile sig_atomic_t g_force_depart = 0;
static volatile sig_atomic_t g_close_station = 0;

/** Handler SIGALRM: oznacza upływ czasu postoju T na peronie. */
static void handle_depart_alarm(int signum) {
    (void)signum;
    g_depart_alarm = 1;
}

/** Handler SIGUSR1: zgłasza żądanie wymuszonego odjazdu od zawiadowcy. */
static void handle_force_depart(int signum) {
    (void)signum;
    g_force_depart = 1;
}

/** Handler SIGUSR2: zgłasza zamknięcie stacji. */
static void handle_close_station(int signum) {
    (void)signum;
    g_close_station = 1;
}

/**
 * Uruchamia timer postoju ITIMER_REAL na depart_sec sekund (minimum 1 s).
 * Interwał powtórki 0.5 s zabezpiecza przed utratą alarmu tuż przed msgrcv().
 */
static void timer_start_depart(int depart_sec) {
    struct itimerval itv;
    int sec = (depart_sec >= 1) ? depart_sec : 1;

    /* Pierwszy SIGALRM po T s; powtórka co 0.5 s chroni przed wyścigiem przed msgrcv. */
    itv.it_value.tv_sec = sec;
    itv.it_value.tv_usec = 0;
    itv.it_interval.tv_sec = 0;
    itv.it_interval.tv_usec = 500000;

    if (setitimer(ITIMER_REAL, &itv, NULL) == -1) {
        metro_warn("setitimer(start)");
    }
}

/** Zatrzymuje timer postoju ITIMER_REAL. */
static void timer_stop(void) {
    struct itimerval itv;
    itv.it_value.tv_sec = 0;
    itv.it_value.tv_usec = 0;
    itv.it_interval.tv_sec = 0;
    itv.it_interval.tv_usec = 0;

    if (setitimer(ITIMER_REAL, &itv, NULL) == -1) {
        metro_warn("setitimer(stop)");
    }
}

/**
 * Losuje czas przejazdu T_i (w sekundach) z zakresu właściwego dla kierunku A lub B.
 * Korzysta z reentrantnej funkcji rand_r() na indywidualnym ziarnie składu.
 */
static int random_trip_sec(unsigned int *seed, const SimConfig *cfg,
                           MetroDirection dir) {
    int min_s = (dir == DIR_A) ? cfg->trip_a_min_sec : cfg->trip_b_min_sec;
    int max_s = (dir == DIR_A) ? cfg->trip_a_max_sec : cfg->trip_b_max_sec;

    if (min_s < 0) {
        min_s = 0;
    }
    if (max_s <= min_s) {
        return min_s;
    }
    unsigned int span = (unsigned int)(max_s - min_s + 1);
    return min_s + (int)(rand_r(seed) % span);
}

/**
 * Realizuje czas trwania kursu przez nanosleep() z wznawianiem po EINTR.
 * Sygnał SIGUSR1 w trasie jest ignorowany; SIGUSR2 pozostaje w g_close_station.
 */
static void sleep_trip_sec(int seconds) {
    if (seconds <= 0) {
        return;
    }
    struct timespec req;
    struct timespec rem;
    req.tv_sec = seconds;
    req.tv_nsec = 0;

    while (nanosleep(&req, &rem) == -1) {
        if (errno != EINTR || signals_stop_requested()) {
            break;
        }
        /* SIGUSR1 w trakcie jazdy ignorujemy; SIGUSR2 zapamiętuje g_close_station. */
        if (g_force_depart) {
            g_force_depart = 0;
        }
        req = rem;
    }
}

/**
 * Zwalnia peron, jeżeli jest aktualnie zajęty przez skład train_id, i budzi
 * kolejny czekający skład przez SEM_PLATFORM_READY.
 * Wymaga wcześniejszego zajęcia SEM_SHM_MUTEX przez wywołującego.
 */
static void release_platform_locked(const MetroIpc *ipc, int train_id) {
    if (ipc->shm->current_train_idx == train_id) {
        ipc->shm->current_train_idx = -1;
        ipc->shm->passengers_on_board = 0;
        ipc->shm->bikes_on_board = 0;
        if (ipc_sem_post(ipc->sem_id, SEM_PLATFORM_READY) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(post SEM_PLATFORM_READY)");
        }
    }
}

/**
 * Przejmuje peron w sposób wyłączny (bez busy waiting).
 * Przed oddaniem sterowania do pętli załadunku zużywa nieblokująco (IPC_NOWAIT)
 * zaległe żetony SEM_PLATFORM_READY i SEM_TRAIN_DEPART.
 *
 * Zwraca: 1 gdy przejęto peron, 0 gdy kończymy (stacja zamknięta lub stop),
 *        -1 przy błędzie IPC.
 */
static int acquire_platform(const MetroIpc *ipc, int train_id,
                            MetroDirection *out_dir, int *out_closed) {
    while (!signals_stop_requested()) {
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno == EIDRM || errno == EINVAL) {
                *out_closed = 1;
                return 0;
            }
            metro_warn("semop(lock SEM_SHM_MUTEX)");
            return -1;
        }

        if (g_close_station && ipc->shm->station_open) {
            ipc->shm->station_open = 0;
        }
        if (!ipc->shm->station_open) {
            ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
            *out_closed = 1;
            return 0;
        }

        if (ipc->shm->current_train_idx == -1) {
            ipc->shm->current_train_idx = train_id;
            ipc->shm->current_dir = ipc->shm->trains[train_id].direction;
            ipc->shm->passengers_on_board = 0;
            ipc->shm->bikes_on_board = 0;
            ipc->shm->trains[train_id].state = TRAIN_BOARDING;
            ipc->shm->trains[train_id].passengers = 0;
            ipc->shm->trains[train_id].bikes = 0;
            *out_dir = ipc->shm->current_dir;
            *out_closed = 0;

            /* Zużyj ewentualny zaległy token wybudzenia, by semafor nie rósł bez limitu. */
            (void)ipc_sem_op(ipc->sem_id, SEM_PLATFORM_READY, -1, IPC_NOWAIT, 0);
            (void)ipc_sem_op(ipc->sem_id, SEM_TRAIN_DEPART, -1, IPC_NOWAIT, 0);

            if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
                metro_warn("semop(unlock SEM_SHM_MUTEX)");
                return -1;
            }
            return 1;
        }

        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
            return -1;
        }

        if (ipc_sem_wait_intr(ipc->sem_id, SEM_PLATFORM_READY) == -1) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EIDRM || errno == EINVAL) {
                *out_closed = 1;
                return 0;
            }
            metro_warn("semop(wait SEM_PLATFORM_READY)");
            return -1;
        }
    }

    *out_closed = 1;
    return 0;
}

/**
 * Nieblokująco (IPC_NOWAIT) opróżnia kolejkę msg_board_id po zamknięciu stacji,
 * priorytetyzując typy <= MSG_BOARD_REQ_VIP.
 *
 * Pseudokod:
 *   dopóki nie otrzymano SIGINT/SIGTERM:
 *       n := msgrcv(msg_board_id, -MSG_BOARD_REQ_VIP, IPC_NOWAIT)
 *       jeśli n < 0: zakończ pętlę (ENOMSG / EIDRM / EINVAL lub ostrzeżenie)
 *       pod SEM_SHM_MUTEX: passengers_rejected += (seats_needed == 2 ? 2 : 1)
 *       jeśli passenger_pid > 0: wyślij BoardRespMsg(boarded=0, BOARD_ERR_CLOSED)
 *       zaloguj odrzucenie po zamknięciu stacji
 */
static void drain_queue_closed(const MetroIpc *ipc, MetroLogger *logger,
                               int train_id) {
    BoardReqMsg req;
    while (!signals_stop_requested()) {
        ssize_t n = ipc_msg_recv(ipc->msg_board_id, &req, BOARD_REQ_SIZE,
                                 -MSG_BOARD_REQ_VIP, IPC_NOWAIT, 0);
        if (n < 0) {
            if (errno != ENOMSG && errno != EIDRM && errno != EINVAL) {
                metro_warn("msgrcv(drain_queue_closed)");
            }
            break;
        }

        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            int rej_seats = (req.seats_needed == 2) ? 2 : 1;
            ipc->shm->passengers_rejected += rej_seats;
            (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
        }

        if (req.passenger_pid > 0) {
            BoardRespMsg resp;
            resp.mtype = 0;
            resp.boarded = 0;
            resp.train_id = train_id;
            resp.reject_reason = BOARD_ERR_CLOSED;
            if (boarding_send_response(ipc->msg_board_id,
                                       req.passenger_pid, &resp) == -1 &&
                errno != EIDRM && errno != EINVAL) {
                metro_warn("msgsnd(drain_queue_closed)");
            }
        }

        logger_log(logger, LOG_INFO,
                   "Sklad #%d odrzucil PID=%ld po zamknieciu stacji (powod=%s).",
                   train_id, (long)req.passenger_pid,
                   boarding_reason_str(BOARD_ERR_CLOSED));
    }
}

/**
 * Cofa zmiany w licznikach SHM i zajętości wejścia, jeśli po zaakceptowaniu
 * pasażera wysyłka BoardRespMsg nie powiodła się.
 * Gdy skład jest w stanie TRAIN_DEPARTING i wejścia opustoszały, budzi SEM_TRAIN_DEPART.
 */
static void rollback_accepted_passenger(const MetroIpc *ipc, int train_id,
                                        const BoardReqMsg *req) {
    int should_wake = 0;
    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        ipc->shm->passengers_on_board -= req->seats_needed;
        if (ipc->shm->passengers_on_board < 0) {
            ipc->shm->passengers_on_board = 0;
        }
        ipc->shm->bikes_on_board -= req->has_bike;
        if (ipc->shm->bikes_on_board < 0) {
            ipc->shm->bikes_on_board = 0;
        }
        ipc->shm->trains[train_id].passengers = ipc->shm->passengers_on_board;
        ipc->shm->trains[train_id].bikes = ipc->shm->bikes_on_board;
        ipc->shm->passengers_boarded -= req->seats_needed;
        if (ipc->shm->passengers_boarded < 0) {
            ipc->shm->passengers_boarded = 0;
        }
        if (req->entrance_idx >= 0 && req->entrance_idx < METRO_NUM_ENTRANCES &&
            ipc->shm->entrances_busy[req->entrance_idx] > 0) {
            ipc->shm->entrances_busy[req->entrance_idx]--;
        }
        int total_busy = 0;
        for (int i = 0; i < METRO_NUM_ENTRANCES; ++i) {
            total_busy += ipc->shm->entrances_busy[i];
        }
        if (total_busy == 0 && ipc->shm->current_train_idx == train_id &&
            ipc->shm->trains[train_id].state == TRAIN_DEPARTING) {
            should_wake = 1;
        }
        (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
    }

    if (should_wake) {
        (void)ipc_sem_post(ipc->sem_id, SEM_TRAIN_DEPART);
    }
}

/**
 * Rozpatruje pojedyncze żądanie wsiadania BoardReqMsg pod SEM_SHM_MUTEX.
 * - Odmowy trwałe (closed, brak biletu, błędny pakiet) zwiększają passengers_rejected.
 * - Odmowy tymczasowe (odjazd, zły kierunek, brak miejsca P/R) nie zwiększają
 *   licznika odrzuceń, dzięki czemu pasażer może ponowić próbę na kolejnym składzie.
 * - Po akceptacji aktualizuje liczniki składu i wejścia; błąd msgsnd() wywołuje rollback.
 */
static void process_board_request(const MetroIpc *ipc, MetroLogger *logger,
                                  int train_id, MetroDirection train_dir,
                                  const BoardReqMsg *req) {
    BoardRespMsg resp;
    resp.mtype = 0;
    resp.boarded = 0;
    resp.train_id = train_id;
    resp.reject_reason = BOARD_ERR_INVALID;

    if (boarding_validate_request(req) == -1) {
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            ipc->shm->passengers_rejected++;
            (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
        }
        if (req->passenger_pid > 0) {
            (void)boarding_send_response(ipc->msg_board_id,
                                         req->passenger_pid, &resp);
        }
        logger_log(logger, LOG_INFO,
                   "Sklad #%d odrzucil niepoprawne zadanie PID=%ld (powod=%s).",
                   train_id, (long)req->passenger_pid,
                   boarding_reason_str(BOARD_ERR_INVALID));
        return;
    }

    int accepted = 0;
    int on_board_now = 0;
    int bikes_now = 0;
    int cap_p = 0;
    int cap_r = 0;

    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
        if (errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(lock SEM_SHM_MUTEX)");
        }
        return;
    }

    if (g_close_station && ipc->shm->station_open) {
        ipc->shm->station_open = 0;
    }

    int closed = !ipc->shm->station_open;
    int still_boarding = (ipc->shm->current_train_idx == train_id &&
                          ipc->shm->trains[train_id].state == TRAIN_BOARDING &&
                          !g_depart_alarm && !g_force_depart &&
                          !ipc->shm->force_depart);

    cap_p = ipc->shm->cfg.train_capacity_p;
    cap_r = ipc->shm->cfg.bike_capacity_r;

    int perm_reject = 0;
    if (closed) {
        resp.reject_reason = BOARD_ERR_CLOSED;
        perm_reject = 1;
    } else if (!still_boarding) {
        resp.reject_reason = BOARD_ERR_DEPARTING;
    } else if (req->ticket_id <= 0) {
        resp.reject_reason = BOARD_ERR_NO_TICKET;
        perm_reject = 1;
    } else if (req->direction != train_dir) {
        resp.reject_reason = BOARD_ERR_WRONG_DIR;
    } else if (ipc->shm->passengers_on_board + req->seats_needed > cap_p) {
        resp.reject_reason = BOARD_ERR_NO_SPACE;
    } else if (req->has_bike && (ipc->shm->bikes_on_board + 1 > cap_r)) {
        resp.reject_reason = BOARD_ERR_NO_SPACE;
    } else {
        accepted = 1;
        resp.boarded = 1;
        resp.reject_reason = BOARD_OK;
        ipc->shm->passengers_on_board += req->seats_needed;
        ipc->shm->bikes_on_board += req->has_bike;
        ipc->shm->trains[train_id].passengers = ipc->shm->passengers_on_board;
        ipc->shm->trains[train_id].bikes = ipc->shm->bikes_on_board;
        ipc->shm->passengers_boarded += req->seats_needed;
        ipc->shm->entrances_busy[req->entrance_idx]++;
    }

    if (perm_reject) {
        ipc->shm->passengers_rejected += req->seats_needed;
    }
    on_board_now = ipc->shm->passengers_on_board;
    bikes_now = ipc->shm->bikes_on_board;

    if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
        errno != EIDRM && errno != EINVAL) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    if (boarding_send_response(ipc->msg_board_id, req->passenger_pid,
                               &resp) == -1) {
        if (errno != EIDRM && errno != EINVAL) {
            metro_warn("msgsnd(BoardRespMsg)");
        }
        if (accepted) {
            rollback_accepted_passenger(ipc, train_id, req);
        }
        return;
    }

    if (accepted) {
        logger_log(logger, LOG_INFO,
                   "Sklad #%d wpuscil PID=%ld (bilet=%d, %s, miejsca=%d, rower=%d, "
                   "wejscie=%d, stan=%d/%d, rowery=%d/%d).",
                   train_id, (long)req->passenger_pid, req->ticket_id,
                   req->is_vip ? "VIP" : "STD", req->seats_needed,
                   req->has_bike, req->entrance_idx,
                   on_board_now, cap_p, bikes_now, cap_r);
    } else {
        logger_log(logger, LOG_INFO,
                   "Sklad #%d odmowil PID=%ld (bilet=%d, powod=%s).",
                   train_id, (long)req->passenger_pid, req->ticket_id,
                   boarding_reason_str(resp.reject_reason));
    }
}

/**
 * Czeka na zakończenie przejścia pasażerów będących jeszcze w progach wejść 0..2.
 * Blokuje się na SEM_TRAIN_DEPART; przy EINTR ponownie sumuje entrances_busy[].
 */
static void wait_entrances_clear(const MetroIpc *ipc, MetroLogger *logger,
                                 int train_id, int busy_sum) {
    if (busy_sum <= 0 || signals_stop_requested()) {
        return;
    }

    logger_log(logger, LOG_INFO,
               "Sklad #%d zamyka drzwi - czeka na oproznienie wejsc (w progu=%d).",
               train_id, busy_sum);

    while (!signals_stop_requested()) {
        if (ipc_sem_wait_intr(ipc->sem_id, SEM_TRAIN_DEPART) == 0) {
            break;
        }
        if (errno == EIDRM || errno == EINVAL) {
            break;
        }
        if (errno != EINTR) {
            metro_warn("semop(wait SEM_TRAIN_DEPART)");
            break;
        }
        /* Po sygnale (np. spóźniony SIGALRM/SIGUSR1) sprawdź stan wejść. */
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            int sum = 0;
            for (int i = 0; i < METRO_NUM_ENTRANCES; ++i) {
                sum += ipc->shm->entrances_busy[i];
            }
            (void)ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX);
            if (sum == 0) {
                break;
            }
        }
    }
}

/**
 * Punkt wejścia procesu maszynisty (bin/maszynista <train_id>).
 *
 * Pseudokod głównej pętli składu:
 *   waliduj train_id; zainstaluj handlery SIGINT/SIGTERM/SIGALRM/SIGUSR1/SIGUSR2
 *   podłącz IPC i logger; opublikuj PID składu w StationShm
 *   dopóki nie otrzymano SIGINT/SIGTERM:
 *       acquire_platform() -> jeśli zamknięto, wywołaj drain_queue_closed() i przerwij
 *       wyzeruj g_depart_alarm/g_force_depart; uruchom timer T (ITIMER_REAL)
 *       // Pętla załadunku:
 *       dopóki !SIGUSR2 && !SIGUSR1 && !g_depart_alarm && !stop:
 *           odbierz żądanie priorytetem VIP (boarding_recv_request_vip_first)
 *           jeśli EINTR: kontynuuj (ponownie sprawdź warunki odjazdu)
 *           process_board_request() (limity P/R, kierunek, bilet)
 *       zatrzymaj timer; ustaw stan TRAIN_DEPARTING; poczekaj na puste wejścia (SEM_TRAIN_DEPART)
 *       jeśli stacja zamknięta i 0 osób na pokładzie:
 *           zwolnij peron; drain_queue_closed(); przerwij bez kursu
 *       ustaw TRAIN_IN_TRANSIT i zwolnij peron (kolejny skład może podjechać)
 *       wykonaj kurs nanosleep(random_trip_sec(A lub B))
 *       dolicz dostarczonych pasażerów, odwróć kierunek (A <-> B)
 *       jeśli stacja zamknięta: drain_queue_closed(); przerwij
 *   cleanup: zatrzymaj timer, zwolnij peron, ustaw TRAIN_FINISHED,
 *            zmniejsz trains_active, obudź SEM_PLATFORM_READY;
 *            jeśli trains_active == 0 -> drain_queue_closed()
 */
int main(int argc, char *argv[]) {
    if (argc != 2) {
        metro_error_msg("Użycie wewnętrzne: %s <train_id>",
                        (argc > 0 && argv[0] != NULL) ? argv[0] : "maszynista");
        return EXIT_FAILURE;
    }

    int train_id = -1;
    if (metro_parse_int(argv[1], 0, METRO_MAX_TRAINS - 1, &train_id) == -1) {
        metro_error_msg("Niepoprawny identyfikator pociągu: '%s'.", argv[1]);
        return EXIT_FAILURE;
    }

    if (signals_install_shutdown_handlers() == -1 ||
        signals_install_handler(SIGALRM, handle_depart_alarm, 0) == -1 ||
        signals_install_handler(METRO_SIG_FORCE_DEPART,
                                handle_force_depart, 0) == -1 ||
        signals_install_handler(METRO_SIG_CLOSE_STATION,
                                handle_close_station, 0) == -1) {
        return EXIT_FAILURE;
    }

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_attach(&logger, ipc.sem_id, "MASZYNISTA", METRO_LOG_FILE, 1) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    if (train_id >= ipc.shm->cfg.num_trains) {
        int max_id = ipc.shm->cfg.num_trains - 1;
        (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        metro_error_msg("Identyfikator pociągu #%d poza zakresem [0..%d].",
                        train_id, max_id);
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    SimConfig cfg = ipc.shm->cfg;
    ipc.shm->trains[train_id].pid = getpid();
    MetroDirection start_dir = ipc.shm->trains[train_id].direction;

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
    }

    unsigned int seed = (unsigned int)time(NULL) ^
                        ((unsigned int)getpid() * 2654435761u) ^
                        (unsigned int)(train_id + 1);

    logger_log(&logger, LOG_INFO,
               "Maszynista skladu #%d uruchomiony (kierunek=%s, P=%d, R=%d, T=%ds).",
               train_id, metro_dir_str(start_dir),
               cfg.train_capacity_p, cfg.bike_capacity_r,
               cfg.depart_interval_sec);

    while (!signals_stop_requested()) {
        MetroDirection dir = DIR_A;
        int closed = 0;
        int acq = acquire_platform(&ipc, train_id, &dir, &closed);
        if (acq <= 0) {
            if (closed && !signals_stop_requested()) {
                drain_queue_closed(&ipc, &logger, train_id);
            }
            break;
        }

        /* Świeży skład na peronie: wyzeruj flagi sprzed postoju i uruchom zegar T. */
        g_depart_alarm = 0;
        g_force_depart = 0;
        timer_start_depart(cfg.depart_interval_sec);

        logger_log(&logger, LOG_INFO,
                   "Sklad #%d podstawiony na peron (kierunek=%s, P=%d, R=%d, T=%ds).",
                   train_id, metro_dir_str(dir),
                   cfg.train_capacity_p, cfg.bike_capacity_r,
                   cfg.depart_interval_sec);

        /* Pętla przyjmowania pasażerów (bez busy waiting). */
        const char *depart_reason = "timer";
        while (!signals_stop_requested()) {
            int shm_force = 0;
            int shm_closed = 0;
            if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
                if (g_close_station && ipc.shm->station_open) {
                    ipc.shm->station_open = 0;
                }
                shm_force = ipc.shm->force_depart;
                shm_closed = !ipc.shm->station_open;
                (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
            }

            if (shm_closed) {
                depart_reason = "SIGUSR2";
                break;
            }
            if (g_force_depart || shm_force) {
                depart_reason = "SIGUSR1";
                break;
            }
            if (g_depart_alarm) {
                depart_reason = "timer";
                break;
            }

            BoardReqMsg req;
            if (boarding_recv_request_vip_first(ipc.msg_board_id, &req) == -1) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno != EIDRM && errno != EINVAL) {
                    metro_warn("boarding_recv_request_vip_first");
                }
                break;
            }

            process_board_request(&ipc, &logger, train_id, dir, &req);
        }

        timer_stop();

        int busy_sum = 0;
        int on_board = 0;
        int bikes = 0;
        int is_closed = 0;

        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            if (g_close_station && ipc.shm->station_open) {
                ipc.shm->station_open = 0;
            }
            ipc.shm->trains[train_id].state = TRAIN_DEPARTING;
            ipc.shm->force_depart = 0;
            for (int i = 0; i < METRO_NUM_ENTRANCES; ++i) {
                busy_sum += ipc.shm->entrances_busy[i];
            }
            on_board = ipc.shm->passengers_on_board;
            bikes = ipc.shm->bikes_on_board;
            is_closed = !ipc.shm->station_open;
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        }

        wait_entrances_clear(&ipc, &logger, train_id, busy_sum);

        if (signals_stop_requested()) {
            break;
        }

        /* Po zamknięciu stacji pusty skład nie rusza w kurs — kończy pracę. */
        if (is_closed && on_board == 0) {
            if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
                release_platform_locked(&ipc, train_id);
                (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
            }
            drain_queue_closed(&ipc, &logger, train_id);
            logger_log(&logger, LOG_INFO,
                       "Sklad #%d konczy prace bez kursu (stacja zamknieta, 0 pasazerow).",
                       train_id);
            break;
        }

        if (on_board > cfg.train_capacity_p || bikes > cfg.bike_capacity_r) {
            logger_log(&logger, LOG_INFO,
                       "BLAD NIEZMIENNIKA skladu #%d: pas=%d/%d, row=%d/%d.",
                       train_id, on_board, cfg.train_capacity_p,
                       bikes, cfg.bike_capacity_r);
        }

        /* Odjazd: zwolnienie peronu natychmiast udostępnia go kolejnemu składowi. */
        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            on_board = ipc.shm->passengers_on_board;
            bikes = ipc.shm->bikes_on_board;
            ipc.shm->trains[train_id].state = TRAIN_IN_TRANSIT;
            ipc.shm->trains[train_id].passengers = on_board;
            ipc.shm->trains[train_id].bikes = bikes;
            release_platform_locked(&ipc, train_id);
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        }

        g_depart_alarm = 0;
        g_force_depart = 0;

        int trip_sec = random_trip_sec(&seed, &cfg, dir);
        logger_log(&logger, LOG_INFO,
                   "Sklad #%d odjezdza w kierunku %s (pasazerowie=%d/%d, "
                   "rowery=%d/%d, czas_kursu=%ds, powod=%s).",
                   train_id, metro_dir_str(dir),
                   on_board, cfg.train_capacity_p,
                   bikes, cfg.bike_capacity_r,
                   trip_sec, depart_reason);

        sleep_trip_sec(trip_sec);
        if (signals_stop_requested()) {
            break;
        }

        MetroDirection next_dir = (dir == DIR_A) ? DIR_B : DIR_A;
        int closed_after_trip = 0;

        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
            ipc.shm->trains[train_id].trips_completed++;
            ipc.shm->trains[train_id].total_carried += on_board;
            ipc.shm->passengers_delivered += on_board;
            ipc.shm->trains[train_id].passengers = 0;
            ipc.shm->trains[train_id].bikes = 0;
            ipc.shm->trains[train_id].direction = next_dir;
            if (g_close_station && ipc.shm->station_open) {
                ipc.shm->station_open = 0;
            }
            closed_after_trip = !ipc.shm->station_open;
            (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
        }

        g_force_depart = 0;
        logger_log(&logger, LOG_INFO,
                   "Sklad #%d zakonczyl kurs w kierunku %s (dostarczono=%d, "
                   "nowy_kierunek=%s).",
                   train_id, metro_dir_str(dir), on_board,
                   metro_dir_str(next_dir));

        if (closed_after_trip) {
            drain_queue_closed(&ipc, &logger, train_id);
            break;
        }
    }

    timer_stop();

    int is_last_train = 0;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
        release_platform_locked(&ipc, train_id);
        ipc.shm->trains[train_id].state = TRAIN_FINISHED;
        ipc.shm->trains[train_id].passengers = 0;
        ipc.shm->trains[train_id].bikes = 0;
        if (ipc.shm->trains_active > 0) {
            ipc.shm->trains_active--;
        }
        if (ipc.shm->trains_active == 0) {
            is_last_train = 1;
        }
        /* Obudź ewentualnego innego czekającego maszynistę przy zamykaniu. */
        (void)ipc_sem_post(ipc.sem_id, SEM_PLATFORM_READY);
        if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }

    if (is_last_train && !signals_stop_requested()) {
        drain_queue_closed(&ipc, &logger, train_id);
    }

    logger_log(&logger, LOG_INFO,
               "Maszynista skladu #%d konczy prace (sygnal=%d, zamknieta=%d).",
               train_id, signals_last_stop_signal(), (int)g_close_station);

    logger_close(&logger);
    ipc_detach_all(&ipc);
    return EXIT_SUCCESS;
}
