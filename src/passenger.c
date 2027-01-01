#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file passenger.c
 * @brief Współdzielony moduł logiki pasażera: losowanie i walidacja profilu
 *        (kierunek, wiek, duet z opiekunem, rower, VIP, brak biletu) oraz
 *        przebieg cyklu życia (kasa -> wybór wejścia -> wsiadanie -> przejście).
 */

#include "passenger.h"
#include "boarding.h"
#include "common.h"
#include "signals.h"
#include "ticket.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/** Zwraca 1 z prawdopodobieństwem percent % przy użyciu rand_r(). */
static int roll_percent(unsigned int *seed, int percent) {
    if (percent <= 0) {
        return 0;
    }
    if (percent >= 100) {
        return 1;
    }
    return ((int)(rand_r(seed) % 100u) < percent) ? 1 : 0;
}

/** Zwraca 1 z prawdopodobieństwem permille promili przy użyciu rand_r(). */
static int roll_permille(unsigned int *seed, int permille) {
    if (permille <= 0) {
        return 0;
    }
    if (permille >= 1000) {
        return 1;
    }
    return ((int)(rand_r(seed) % 1000u) < permille) ? 1 : 0;
}

/** Losuje liczbę całkowitą z domkniętego przedziału [min_val..max_val]. */
static int rand_range(unsigned int *seed, int min_val, int max_val) {
    if (max_val <= min_val) {
        return min_val;
    }
    unsigned int span = (unsigned int)(max_val - min_val + 1);
    return min_val + (int)(rand_r(seed) % span);
}

/** Zasypia na ms milisekund przez nanosleep() z wznawianiem po EINTR (chyba że stop). */
static int sleep_ms_intr(int ms) {
    if (ms <= 0) {
        return 0;
    }
    struct timespec req;
    struct timespec rem;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;

    while (nanosleep(&req, &rem) == -1) {
        if (errno == EINTR) {
            if (signals_stop_requested()) {
                return -1;
            }
            req = rem;
            continue;
        }
        return -1;
    }
    return 0;
}

/** Zwiększa licznik passengers_rejected w StationShm o seats (pod SEM_SHM_MUTEX). */
static void count_rejected(const MetroIpc *ipc, int seats) {
    if (seats <= 0) {
        return;
    }
    if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
        ipc->shm->passengers_rejected += seats;
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
        }
    }
}

/** Ustawia domyślne opcje generatora pasażerów (wartości -1 dziedziczone z SimConfig). */
void passenger_gen_options_defaults(PassengerGenOptions *opts) {
    if (opts == NULL) {
        return;
    }
    opts->total_passengers = -1;
    opts->vip_permille = -1;
    opts->unacc_child_percent = 0;
    opts->no_ticket_percent = 0;
}

/** Zwraca tekstowy opis wyniku cyklu życia pasażera. */
const char *passenger_result_str(PassengerResult res) {
    switch (res) {
        case PASSENGER_BOARDED:           return "WSIADL";
        case PASSENGER_REJECTED_KASA:     return "ODMOWA_KASA";
        case PASSENGER_REJECTED_BOARDING: return "ODMOWA_WEJSCIE";
        case PASSENGER_REJECTED_CLOSED:   return "REZYGNACJA_STACJA";
        case PASSENGER_ABORTED:           return "PRZERWANO";
        case PASSENGER_ERROR:             return "BLAD";
        default:                          return "NIEZNANY";
    }
}

/** Sprawdza spójność pól profilu, m.in. seats_needed == (has_guardian ? 2 : 1). */
int passenger_validate_profile(const PassengerProfile *profile) {
    if (profile == NULL) {
        return -1;
    }
    if (profile->direction != DIR_A && profile->direction != DIR_B) {
        return -1;
    }
    if (profile->age < 0 || profile->age > METRO_MAX_AGE) {
        return -1;
    }
    if ((profile->has_guardian != 0 && profile->has_guardian != 1) ||
        (profile->has_bike != 0 && profile->has_bike != 1) ||
        (profile->is_vip != 0 && profile->is_vip != 1) ||
        (profile->skip_ticket != 0 && profile->skip_ticket != 1)) {
        return -1;
    }
    int expected_seats = profile->has_guardian ? 2 : 1;
    if (profile->seats_needed != expected_seats) {
        return -1;
    }
    return 0;
}

/**
 * Losuje atrybuty nowego pasażera zgodnie z SimConfig i opcjami testowymi opts:
 * - dziecko <8 bez opiekuna (test -u): zawsze bez VIP i bez skip_ticket,
 * - duet opiekun + dziecko <8: tylko gdy train_capacity_p >= 2 (seats_needed = 2),
 * - rower: tylko gdy bike_capacity_r > 0,
 * - skip_ticket (test -e): losowane wyłącznie dla pasażerów niebędących VIP
 *   (pasażer VIP zawsze udaje się do kasy).
 */
void passenger_generate_profile(unsigned int *seed, const SimConfig *cfg,
                                const PassengerGenOptions *opts,
                                PassengerProfile *out) {
    if (seed == NULL || cfg == NULL || out == NULL) {
        return;
    }

    int vip_pm = cfg->vip_permille;
    int unacc_pct = 0;
    int no_ticket_pct = 0;
    if (opts != NULL) {
        if (opts->vip_permille >= 0) {
            vip_pm = opts->vip_permille;
        }
        unacc_pct = opts->unacc_child_percent;
        no_ticket_pct = opts->no_ticket_percent;
    }

    memset(out, 0, sizeof(*out));
    out->direction = (rand_r(seed) % 2u == 0u) ? DIR_A : DIR_B;

    /* Kolejnosc losowania: dziecko bez opieki (test), para z opiekunem, dorosły. */
    int unacc = roll_percent(seed, unacc_pct);
    if (unacc) {
        out->age = rand_range(seed, 1, METRO_CHILD_AGE_LIMIT - 1);
        out->has_guardian = 0;
        out->seats_needed = 1;
    } else if (cfg->train_capacity_p >= 2 &&
               roll_percent(seed, cfg->child_percent)) {
        /* Zapisujemy wiek dziecka (<8) z opiekunem=1 i 2 osobnymi miejscami. */
        out->age = rand_range(seed, 1, METRO_CHILD_AGE_LIMIT - 1);
        out->has_guardian = 1;
        out->seats_needed = 2;
    } else {
        out->age = rand_range(seed, METRO_CHILD_AGE_LIMIT, METRO_MAX_AGE);
        out->has_guardian = 0;
        out->seats_needed = 1;
    }

    out->has_bike = (cfg->bike_capacity_r > 0 &&
                     roll_percent(seed, cfg->bike_percent)) ? 1 : 0;

    if (!unacc) {
        out->is_vip = roll_permille(seed, vip_pm) ? 1 : 0;
        if (!out->is_vip) {
            out->skip_ticket = roll_percent(seed, no_ticket_pct) ? 1 : 0;
        }
    }
}

/**
 * Czeka z krótkim snem z jitterem (100-159 ms) na skład przy peronie (TRAIN_BOARDING),
 * który pasuje kierunkiem i ma wolne miejsce (P/R). Pasażer bez biletu (skip_ticket)
 * podchodzi do dowolnego składu na peronie, aby wywołać kontrolowaną odmowę.
 * Zapis last_reject_train/trips zapobiega ponawianiu żądania do tego samego kursu.
 *
 * Zwraca:
 *   1 = skład gotowy do próby wejścia (*out_train_idx, *out_trips),
 *   0 = stacja zamknięta / koniec symulacji / brak aktywnych składów,
 *  -2 = niewystarczająca pojemność P lub R w całej flocie,
 *  -1 = błąd IPC lub przerwanie sygnałem.
 */
static int wait_for_eligible_train(const MetroIpc *ipc,
                                   const PassengerProfile *profile,
                                   int last_reject_train,
                                   int last_reject_trips,
                                   unsigned int *seed,
                                   int *out_train_idx,
                                   int *out_trips) {
    while (!signals_stop_requested()) {
        int sim_running = 0;
        int open = 0;
        int trains_active = 0;
        int cap_p = 0;
        int cap_r = 0;
        int cur = -1;
        MetroDirection cur_dir = DIR_A;
        MetroTrainState state = TRAIN_FINISHED;
        int trips = 0;
        int on_board = 0;
        int bikes = 0;

        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno == EINTR && !signals_stop_requested()) {
                continue;
            }
            return -1;
        }

        sim_running = ipc->shm->simulation_running;
        open = ipc->shm->station_open;
        trains_active = ipc->shm->trains_active;
        cap_p = ipc->shm->cfg.train_capacity_p;
        cap_r = ipc->shm->cfg.bike_capacity_r;
        cur = ipc->shm->current_train_idx;
        cur_dir = ipc->shm->current_dir;
        if (cur >= 0 && cur < METRO_MAX_TRAINS) {
            state = ipc->shm->trains[cur].state;
            trips = ipc->shm->trains[cur].trips_completed;
            on_board = ipc->shm->passengers_on_board;
            bikes = ipc->shm->bikes_on_board;
        }

        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno != EIDRM && errno != EINVAL) {
                metro_warn("semop(unlock SEM_SHM_MUTEX)");
            }
            return -1;
        }

        if (!sim_running || !open || trains_active <= 0) {
            return 0;
        }
        if (profile->seats_needed > cap_p ||
            (profile->has_bike && cap_r < 1)) {
            return -2;
        }

        int eligible = 0;
        if (cur >= 0 && state == TRAIN_BOARDING) {
            if (profile->skip_ticket) {
                eligible = 1;
            } else if (cur_dir == profile->direction) {
                int same_rejected = (cur == last_reject_train &&
                                     trips == last_reject_trips);
                int fits = (on_board + profile->seats_needed <= cap_p) &&
                           (!profile->has_bike || bikes + 1 <= cap_r);
                if (!same_rejected && fits) {
                    eligible = 1;
                }
            }
        }

        if (eligible) {
            *out_train_idx = cur;
            *out_trips = trips;
            return 1;
        }

        /* Krotki sen z jitterem (bez busy waiting i bez kradziezy SEM_PLATFORM_READY). */
        if (sleep_ms_intr(100 + (int)(rand_r(seed) % 60u)) == -1) {
            return -1;
        }
    }

    return -1;
}

/**
 * Realizuje pełny cykl życia pojedynczego pasażera (lub duetu opiekun + dziecko <8).
 *
 * Pseudokod:
 *   jeśli !skip_ticket:
 *       sprawdź simulation_running; wyślij żądanie do kasy (ticket_request_from_kasa)
 *       jeśli odmowa -> zwróć PASSENGER_REJECTED_KASA (licznik odrzuceń aktualizuje kasa)
 *   dopóki nie otrzymano SIGINT/SIGTERM:
 *       wait_for_eligible_train() (0 lub -2 -> dolicz seats_needed do rejected i wyjdź)
 *       wybierz najkrótsze wejście (boarding_choose_entrance: 0/1 bagaż, 2 rower)
 *       wyślij BoardReqMsg i odbierz BoardRespMsg (boarding_request_train)
 *       jeśli boarded == 1: przejdź przez próg (boarding_cross_entrance, 20-80 ms) i zwróć sukces
 *       jeśli odmowa trwała (NO_TICKET / CLOSED / INVALID) -> zakończ (doliczył maszynista)
 *       w przeciwnym razie (tymczasowa) -> zapamiętaj kurs i czekaj na kolejny skład
 */
PassengerResult passenger_run_lifecycle(const MetroIpc *ipc,
                                        MetroLogger *logger,
                                        const PassengerProfile *profile,
                                        unsigned int *seed) {
    if (ipc == NULL || ipc->shm == NULL || profile == NULL || seed == NULL) {
        return PASSENGER_ERROR;
    }
    if (passenger_validate_profile(profile) == -1) {
        metro_error_msg("passenger_run_lifecycle: niepoprawny profil pasażera.");
        return PASSENGER_ERROR;
    }

    pid_t self = getpid();
    int ticket_id = 0;

    if (logger != NULL) {
        logger_log(logger, profile->is_vip ? LOG_VIP : LOG_EVENT,
                   "Przybyl pasazer: kier=%s, wiek=%d, opiekun=%d, miejsca=%d, rower=%d, vip=%d, bez_biletu=%d.",
                   metro_dir_str(profile->direction), profile->age,
                   profile->has_guardian, profile->seats_needed,
                   profile->has_bike, profile->is_vip, profile->skip_ticket);
    }

    /* Etap 1: Kasa biletowa (rejestracja lub odmowa). */
    if (!profile->skip_ticket) {
        int running = 0;
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
            return (errno == EINTR) ? PASSENGER_ABORTED : PASSENGER_ERROR;
        }
        running = ipc->shm->simulation_running;
        if (ipc_sem_unlock(ipc->sem_id, SEM_SHM_MUTEX) == -1) {
            return (errno == EINTR) ? PASSENGER_ABORTED : PASSENGER_ERROR;
        }
        if (!running) {
            count_rejected(ipc, profile->seats_needed);
            return PASSENGER_REJECTED_CLOSED;
        }

        TicketReqMsg treq;
        memset(&treq, 0, sizeof(treq));
        treq.passenger_pid = self;
        treq.direction = profile->direction;
        treq.age = profile->age;
        treq.has_guardian = profile->has_guardian;
        treq.seats_needed = profile->seats_needed;
        treq.has_bike = profile->has_bike;
        treq.is_vip = profile->is_vip;

        TicketRespMsg tresp;
        if (ticket_request_from_kasa(ipc->msg_ticket_id, ipc->sem_id, ipc->shm,
                                     &treq, &tresp) == -1) {
            if (errno == EINTR || errno == EIDRM || errno == EINVAL) {
                return PASSENGER_ABORTED;
            }
            metro_warn("ticket_request_from_kasa");
            return PASSENGER_ERROR;
        }

        if (!tresp.approved) {
            if (logger != NULL) {
                logger_log(logger, LOG_WARN,
                           "Pasazer odrzucony w kasie (powod=%s).",
                           ticket_reason_str(tresp.reason));
            }
            return PASSENGER_REJECTED_KASA;
        }
        ticket_id = tresp.ticket_id;
    } else if (logger != NULL) {
        logger_log(logger, LOG_WARN,
                   "Pasazer pomija kase i idzie na peron bez biletu (kier=%s).",
                   metro_dir_str(profile->direction));
    }

    /* Etap 2: Oczekiwanie na wlasciwy sklad i wsiadanie najkrotsza kolejka. */
    int last_reject_train = -1;
    int last_reject_trips = -1;

    while (!signals_stop_requested()) {
        int seen_train = -1;
        int seen_trips = 0;
        int wait_rc = wait_for_eligible_train(ipc, profile,
                                              last_reject_train,
                                              last_reject_trips,
                                              seed, &seen_train, &seen_trips);
        if (wait_rc == 0) {
            count_rejected(ipc, profile->seats_needed);
            if (logger != NULL) {
                logger_log(logger, LOG_WARN,
                           "Pasazer rezygnuje przed wejsciem (stacja zamknieta lub brak skladow).");
            }
            return PASSENGER_REJECTED_CLOSED;
        }
        if (wait_rc == -2) {
            count_rejected(ipc, profile->seats_needed);
            if (logger != NULL) {
                logger_log(logger, LOG_WARN,
                           "Pasazer nie miesci sie w zadnym skladzie (P lub R za male).");
            }
            return PASSENGER_REJECTED_CLOSED;
        }
        if (wait_rc < 0) {
            return signals_stop_requested() ? PASSENGER_ABORTED : PASSENGER_ERROR;
        }

        int entrance = -1;
        if (boarding_choose_entrance(ipc->sem_id, ipc->shm,
                                     profile->has_bike, &entrance) == -1) {
            if (errno == EINTR || errno == EIDRM || errno == EINVAL) {
                return PASSENGER_ABORTED;
            }
            metro_warn("boarding_choose_entrance");
            return PASSENGER_ERROR;
        }

        BoardReqMsg breq;
        memset(&breq, 0, sizeof(breq));
        breq.passenger_pid = self;
        breq.ticket_id = ticket_id;
        breq.direction = profile->direction;
        breq.seats_needed = profile->seats_needed;
        breq.has_bike = profile->has_bike;
        breq.is_vip = profile->is_vip;
        breq.entrance_idx = entrance;

        BoardRespMsg bresp;
        if (boarding_request_train(ipc->msg_board_id, ipc->sem_id, ipc->shm,
                                   &breq, &bresp) == -1) {
            if (errno == EINTR || errno == EIDRM || errno == EINVAL) {
                return PASSENGER_ABORTED;
            }
            metro_warn("boarding_request_train");
            return PASSENGER_ERROR;
        }

        if (bresp.boarded == 1) {
            int cross_ms = rand_range(seed, 20, 80);
            if (boarding_cross_entrance(ipc->sem_id, ipc->shm,
                                        entrance, cross_ms) == -1) {
                if (errno == EINTR || errno == EIDRM || errno == EINVAL) {
                    return PASSENGER_ABORTED;
                }
                metro_warn("boarding_cross_entrance");
                return PASSENGER_ERROR;
            }
            if (logger != NULL) {
                logger_log(logger, profile->is_vip ? LOG_VIP : LOG_EVENT,
                           "Pasazer wsiadl do skladu #%d (kier=%s, bilet=#%d, wejscie=%d, miejsca=%d, rower=%d, czas_wejscia=%dms).",
                           bresp.train_id, metro_dir_str(profile->direction),
                           ticket_id, entrance, profile->seats_needed,
                           profile->has_bike, cross_ms);
            }
            return PASSENGER_BOARDED;
        }

        if (bresp.reject_reason == BOARD_ERR_NO_TICKET ||
            bresp.reject_reason == BOARD_ERR_CLOSED ||
            bresp.reject_reason == BOARD_ERR_INVALID) {
            if (logger != NULL) {
                logger_log(logger, LOG_WARN,
                           "Odmowa wejscia do skladu #%d (powod=%s).",
                           bresp.train_id,
                           boarding_reason_str(bresp.reject_reason));
            }
            return PASSENGER_REJECTED_BOARDING;
        }

        /* Odmowa tymczasowa -> czekamy na inny sklad lub nastepny kurs. */
        last_reject_train = (bresp.train_id >= 0) ? bresp.train_id : seen_train;
        last_reject_trips = seen_trips;
        if (logger != NULL) {
            logger_log(logger, LOG_INFO,
                       "Oczekiwanie na kolejny sklad po odmowie ze skladu #%d (powod=%s).",
                       bresp.train_id, boarding_reason_str(bresp.reject_reason));
        }
        if (sleep_ms_intr(100 + (int)(rand_r(seed) % 60u)) == -1) {
            return PASSENGER_ABORTED;
        }
    }

    return PASSENGER_ABORTED;
}
