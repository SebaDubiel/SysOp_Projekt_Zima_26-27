#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "passenger.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static void test_profile_generation_offline(void) {
    SimConfig cfg;
    metro_config_defaults(&cfg);
    cfg.vip_permille = 50; /* 5% do czytelnej weryfikacji statystycznej */
    cfg.bike_percent = 30;
    cfg.child_percent = 20;

    PassengerGenOptions opts;
    passenger_gen_options_defaults(&opts);
    opts.unacc_child_percent = 5;
    opts.no_ticket_percent = 5;

    unsigned int seed = 42u;
    int all_valid = 1;
    int vip_count = 0;
    int child_pair_count = 0;
    int unacc_count = 0;

    for (int i = 0; i < 5000; ++i) {
        PassengerProfile p;
        passenger_generate_profile(&seed, &cfg, &opts, &p);
        if (passenger_validate_profile(&p) != 0) {
            all_valid = 0;
        }
        if (p.is_vip) {
            vip_count++;
            if (p.skip_ticket) {
                all_valid = 0;
            }
        }
        if (p.has_guardian) {
            if (p.age >= METRO_CHILD_AGE_LIMIT || p.seats_needed != 2) {
                all_valid = 0;
            }
            child_pair_count++;
        } else if (p.age < METRO_CHILD_AGE_LIMIT) {
            if (p.seats_needed != 1) {
                all_valid = 0;
            }
            unacc_count++;
        }
    }

    check(all_valid, "Offline: 5000 wygenerowanych profili spelnia wszystkie reguly");
    check(vip_count >= 170 && vip_count <= 330,
          "Offline: udzial VIP dla 50 promili miesci sie w [170..330]/5000");
    check(child_pair_count > 500 && unacc_count > 100,
          "Offline: generowane sa zarowno pary z opiekunem, jak i dzieci bez opieki");

    /* Sprawdzenie brzegowych ograniczen P=1 i R=0. */
    SimConfig tiny = cfg;
    tiny.train_capacity_p = 1;
    tiny.bike_capacity_r = 0;
    tiny.bike_percent = 100;
    tiny.child_percent = 100;
    passenger_gen_options_defaults(&opts);

    int tiny_ok = 1;
    for (int i = 0; i < 200; ++i) {
        PassengerProfile p;
        passenger_generate_profile(&seed, &tiny, &opts, &p);
        if (p.has_bike != 0 || p.seats_needed != 1) {
            tiny_ok = 0;
        }
    }
    check(tiny_ok, "Offline: brak rowerow przy R=0 i brak par 2-osobowych przy P=1");
}

static int wait_for_train_dir(const MetroIpc *ipc, int timeout_ms,
                              MetroDirection *out_dir) {
    int waited = 0;
    while (waited <= timeout_ms) {
        if (ipc_sem_lock(ipc->sem_id, SEM_SHM_MUTEX) == 0) {
            int cur = ipc->shm->current_train_idx;
            if (cur >= 0 && cur < METRO_MAX_TRAINS &&
                ipc->shm->trains[cur].state == TRAIN_BOARDING) {
                *out_dir = ipc->shm->current_dir;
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

int main(void) {
    test_profile_generation_offline();

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        metro_error_msg("Uruchom najpierw ./bin/metro -n 2 -p 6 -r 2 -t 15 w pierwszym terminalu.");
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_attach(&logger, ipc.sem_id, "PASS_TEST", METRO_LOG_FILE, 0) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    SimConfig cfg;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }
    cfg = ipc.shm->cfg;
    (void)ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);

    MetroDirection active_dir = DIR_A;
    if (wait_for_train_dir(&ipc, 15000, &active_dir) == -1) {
        check(0, "Live: wykryto sklad stojacy przy peronie");
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    unsigned int seed = 1337u;
    PassengerProfile p;
    PassengerResult res;

    /* 1. Dziecko < 8 lat bez opiekuna -> odmowa w kasie. */
    memset(&p, 0, sizeof(p));
    p.direction = active_dir;
    p.age = 6;
    p.has_guardian = 0;
    p.seats_needed = 1;
    res = passenger_run_lifecycle(&ipc, &logger, &p, &seed);
    check(res == PASSENGER_REJECTED_KASA,
          "Live: dziecko 6 lat bez opiekuna odrzucone w kasie");

    /* 2. Pasażer bez biletu -> odmowa przy wejściu do pociągu. */
    memset(&p, 0, sizeof(p));
    p.direction = active_dir;
    p.age = 28;
    p.seats_needed = 1;
    p.skip_ticket = 1;
    res = passenger_run_lifecycle(&ipc, &logger, &p, &seed);
    check(res == PASSENGER_REJECTED_BOARDING,
          "Live: pasazer bez biletu odrzucony przez maszyniste");

    /* 3. Zwykły dorosły z bagażem -> wsiada. */
    memset(&p, 0, sizeof(p));
    p.direction = active_dir;
    p.age = 34;
    p.seats_needed = 1;
    res = passenger_run_lifecycle(&ipc, &logger, &p, &seed);
    check(res == PASSENGER_BOARDED,
          "Live: dorosly z bagazem wsiadl do skladu");

    /* 4. Opiekun z dzieckiem < 8 lat (2 miejsca). */
    if (cfg.train_capacity_p >= 3) {
        memset(&p, 0, sizeof(p));
        p.direction = active_dir;
        p.age = 5;
        p.has_guardian = 1;
        p.seats_needed = 2;
        res = passenger_run_lifecycle(&ipc, &logger, &p, &seed);
        check(res == PASSENGER_BOARDED,
              "Live: opiekun z dzieckiem (2 miejsca) wsiadl do skladu");
    }

    /* 5. VIP z rowerem (wejście nr 3). */
    if (cfg.bike_capacity_r >= 1 && cfg.train_capacity_p >= 4) {
        memset(&p, 0, sizeof(p));
        p.direction = active_dir;
        p.age = 40;
        p.seats_needed = 1;
        p.has_bike = 1;
        p.is_vip = 1;
        res = passenger_run_lifecycle(&ipc, &logger, &p, &seed);
        check(res == PASSENGER_BOARDED,
              "Live: VIP z rowerem wsiadl przez wejscie nr 3");
    }

    printf("Wynik: %d OK, %d FAIL\n", g_passed, g_failed);
    logger_close(&logger);
    ipc_detach_all(&ipc);
    return (g_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
