#ifndef PASSENGER_H
#define PASSENGER_H

#include "ipc.h"
#include "logger.h"
#include "metro.h"

/** Wynik cyklu życia pojedynczego procesu pasażera. */
typedef enum {
    PASSENGER_BOARDED = 0,               /**< Wsiadł do pociągu przez wejście 0..2 */
    PASSENGER_REJECTED_KASA = 1,         /**< Odmowa w kasie (dziecko <8 / zamknięta) */
    PASSENGER_REJECTED_BOARDING = 2,     /**< Trwała odmowa przy wejściu (brak biletu itp.) */
    PASSENGER_REJECTED_CLOSED = 3,       /**< Rezygnacja po zamknięciu stacji lub braku miejsc */
    PASSENGER_ABORTED = 4,               /**< Przerwanie sygnałem SIGINT/SIGTERM */
    PASSENGER_ERROR = -1                 /**< Błąd systemowy / IPC */
} PassengerResult;

/** Atrybuty pojedynczego pasażera (przekazywane z generatora do workera). */
typedef struct {
    MetroDirection direction;   /**< Kierunek podróży (DIR_A lub DIR_B) */
    int age;                    /**< Wiek [0..METRO_MAX_AGE] */
    int has_guardian;           /**< 1 = dziecko <8 lat z opiekunem dorosłym */
    int seats_needed;           /**< 1 = solo, 2 = opiekun + dziecko <8 lat */
    int has_bike;               /**< 1 = rower (wejście nr 3) */
    int is_vip;                 /**< 1 = wcześniejszy bilet VIP (priorytet) */
    int skip_ticket;            /**< 1 = próba wejścia bez biletu (ticket_id=0) */
} PassengerProfile;

/** Dodatkowe opcje generatora pasażerów (opcjonalne flagi CLI). */
typedef struct {
    int total_passengers;       /**< < 0 oznacza wartość z cfg->total_passengers */
    int vip_permille;           /**< < 0 oznacza wartość z cfg->vip_permille */
    int unacc_child_percent;    /**< % dzieci < 8 bez opiekuna [0..100] */
    int no_ticket_percent;      /**< % pasażerów bez biletu [0..100] */
} PassengerGenOptions;

/** Wypełnia opcje generatora domyślnymi wartościami (z configu SHM). */
void passenger_gen_options_defaults(PassengerGenOptions *opts);

/** Zwraca tekstową nazwę wyniku cyklu życia pasażera. */
const char *passenger_result_str(PassengerResult res);

/**
 * Waliduje spójność techniczną i domenową profilu pasażera.
 * Zwraca 0 gdy poprawny lub -1 przy błędnych polach.
 */
int passenger_validate_profile(const PassengerProfile *profile);

/**
 * Losuje profil pasażera na bazie cfg i opcjonalnych nadpisań w opts.
 * Wykorzystuje rand_r(seed). Gdy R == 0 nie losuje rowerów;
 * gdy P < 2 nie losuje duetu opiekun + dziecko (2 miejsca).
 */
void passenger_generate_profile(unsigned int *seed, const SimConfig *cfg,
                                const PassengerGenOptions *opts,
                                PassengerProfile *out);

/**
 * Realizuje pełny cykl życia pasażera:
 *  1) zakup/rejestracja w kasie (chyba że skip_ticket == 1),
 *  2) wybór najkrótszej kolejki (0/1 dla bagażu, 2 dla roweru),
 *  3) wejście do składu z obsługą priorytetu VIP i czekaniem na kolejny
 *     pociąg przy BOARD_ERR_WRONG_DIR / BOARD_ERR_NO_SPACE / BOARD_ERR_DEPARTING,
 *  4) fizyczne przejście przez jednoosobowe wejście (boarding_cross_entrance).
 * Parametr logger może być NULL (brak wpisów do pliku).
 */
PassengerResult passenger_run_lifecycle(const MetroIpc *ipc,
                                        MetroLogger *logger,
                                        const PassengerProfile *profile,
                                        unsigned int *seed);

#endif /* PASSENGER_H */
