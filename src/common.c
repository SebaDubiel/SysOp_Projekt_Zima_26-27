#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

/**
 * @file common.c
 * @brief Funkcje wspólne: raportowanie błędów (errno/perror), klucze ftok(),
 *        konfiguracja domyślna oraz walidacja parametrów CLI.
 */

#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/**
 * Wypisuje błąd krytyczny na stderr (z użyciem perror(), gdy errno != 0)
 * i przerywa bieżący proces kodem EXIT_FAILURE.
 * Zapisuje errno na wejściu, aby fprintf() nie nadpisał kodu błędu systemowego.
 */
void metro_fatal(const char *ctx) {
    int saved_errno = errno;
    const char *label = (ctx != NULL) ? ctx : "błąd krytyczny";

    if (saved_errno != 0) {
        fprintf(stderr, "[FATAL] ");
        errno = saved_errno;
        perror(label);
    } else {
        fprintf(stderr, "[FATAL] %s\n", label);
    }
    exit(EXIT_FAILURE);
}

/**
 * Wypisuje ostrzeżenie na stderr (z użyciem perror(), gdy errno != 0)
 * bez kończenia procesu. Chroni wartość errno przed nadpisaniem przez fprintf().
 */
void metro_warn(const char *ctx) {
    int saved_errno = errno;
    const char *label = (ctx != NULL) ? ctx : "ostrzeżenie";

    if (saved_errno != 0) {
        fprintf(stderr, "[WARN] ");
        errno = saved_errno;
        perror(label);
    } else {
        fprintf(stderr, "[WARN] %s\n", label);
    }
}

/**
 * Wypisuje sformatowany komunikat błędu logicznego / walidacji na stderr
 * z prefiksem "[BŁĄD] ".
 */
void metro_error_msg(const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "[BŁĄD] ");
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");
}

/**
 * Tworzy klucz System V IPC za pomocą ftok(METRO_KEY_FILE, proj_id).
 * W przypadku błędu kończy proces przez metro_fatal().
 */
key_t metro_make_key(int proj_id) {
    errno = 0;
    key_t key = ftok(METRO_KEY_FILE, proj_id);
    if (key == (key_t)-1) {
        metro_fatal("ftok(METRO_KEY_FILE)");
    }
    return key;
}

/**
 * Uzupełnia strukturę SimConfig wartościami domyślnymi.
 * Kierunki A i B mają celowo różne przedziały czasów kursu (T_i).
 */
void metro_config_defaults(SimConfig *cfg) {
    if (cfg == NULL) {
        return;
    }
    cfg->num_trains = 3;
    cfg->train_capacity_p = 12;
    cfg->bike_capacity_r = 3;
    cfg->depart_interval_sec = 5;
    cfg->trip_a_min_sec = 4;
    cfg->trip_a_max_sec = 7;
    cfg->trip_b_min_sec = 6;   /* Inny rozkład niż dla kierunku A */
    cfg->trip_b_max_sec = 10;
    cfg->total_passengers = 40;
    cfg->max_concurrent_proc = 25;
    cfg->spawn_min_ms = 150;
    cfg->spawn_max_ms = 600;
    cfg->bike_percent = 20;
    cfg->child_percent = 15;
    cfg->vip_permille = METRO_VIP_PERMILLE;
}

/**
 * Zwraca tekstową etykietę kierunku pociągu ("A" albo "B").
 */
const char *metro_dir_str(MetroDirection dir) {
    return (dir == DIR_A) ? "A" : "B";
}

/**
 * Ściśle parsuje liczbę całkowitą w podstawie 10 i sprawdza zakres [min_val..max_val].
 * Odrzuca NULL, pusty ciąg, białe znaki z przodu, znaki niebędące cyframi na końcu
 * oraz przepełnienie zakresu (ERANGE). Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int metro_parse_int(const char *str, int min_val, int max_val, int *out) {
    if (str == NULL || out == NULL || str[0] == '\0' || isspace((unsigned char)str[0])) {
        return -1;
    }

    char *endptr = NULL;
    errno = 0;
    long val = strtol(str, &endptr, 10);

    if (errno == ERANGE || endptr == str || *endptr != '\0') {
        return -1;
    }
    if (val < (long)min_val || val > (long)max_val) {
        return -1;
    }

    *out = (int)val;
    return 0;
}

/**
 * Waliduje spójność i zakresy wszystkich parametrów symulacji (m.in. R <= P,
 * poprawność przedziałów min <= max, limity procentowe i promilowe).
 * Przy pierwszym naruszeniu wypisuje przyczynę na stderr i zwraca -1.
 */
int metro_validate_config(const SimConfig *cfg) {
    if (cfg == NULL) {
        metro_error_msg("Brak struktury konfiguracyjnej (NULL).");
        return -1;
    }
    if (cfg->num_trains < 1 || cfg->num_trains > METRO_MAX_TRAINS) {
        metro_error_msg("Liczba pociągów N=%d poza zakresem [1..%d].",
                        cfg->num_trains, METRO_MAX_TRAINS);
        return -1;
    }
    if (cfg->train_capacity_p < 1 || cfg->train_capacity_p > METRO_MAX_CAPACITY_P) {
        metro_error_msg("Pojemność pociągu P=%d poza zakresem [1..%d].",
                        cfg->train_capacity_p, METRO_MAX_CAPACITY_P);
        return -1;
    }
    if (cfg->bike_capacity_r < 0 || cfg->bike_capacity_r > cfg->train_capacity_p) {
        metro_error_msg("Liczba miejsc na rowery R=%d musi mieścić się w [0..P=%d].",
                        cfg->bike_capacity_r, cfg->train_capacity_p);
        return -1;
    }
    if (cfg->depart_interval_sec < 1 || cfg->depart_interval_sec > METRO_MAX_TIME_SEC) {
        metro_error_msg("Interwał odjazdu T=%d s poza zakresem [1..%d].",
                        cfg->depart_interval_sec, METRO_MAX_TIME_SEC);
        return -1;
    }
    if (cfg->trip_a_min_sec < 1 || cfg->trip_a_max_sec < cfg->trip_a_min_sec ||
        cfg->trip_a_max_sec > METRO_MAX_TIME_SEC) {
        metro_error_msg("Niepoprawny czas kursu dla kierunku A [%d..%d] s.",
                        cfg->trip_a_min_sec, cfg->trip_a_max_sec);
        return -1;
    }
    if (cfg->trip_b_min_sec < 1 || cfg->trip_b_max_sec < cfg->trip_b_min_sec ||
        cfg->trip_b_max_sec > METRO_MAX_TIME_SEC) {
        metro_error_msg("Niepoprawny czas kursu dla kierunku B [%d..%d] s.",
                        cfg->trip_b_min_sec, cfg->trip_b_max_sec);
        return -1;
    }
    if (cfg->total_passengers < 1 || cfg->total_passengers > METRO_MAX_PASSENGERS) {
        metro_error_msg("Liczba pasażerów=%d poza zakresem [1..%d].",
                        cfg->total_passengers, METRO_MAX_PASSENGERS);
        return -1;
    }
    if (cfg->max_concurrent_proc < 1 || cfg->max_concurrent_proc > METRO_MAX_CONCURRENT) {
        metro_error_msg("Limit jednoczesnych procesów=%d poza zakresem [1..%d].",
                        cfg->max_concurrent_proc, METRO_MAX_CONCURRENT);
        return -1;
    }
    if (cfg->spawn_min_ms < 0 || cfg->spawn_max_ms < cfg->spawn_min_ms ||
        cfg->spawn_max_ms > 60000) {
        metro_error_msg("Niepoprawny odstęp przychodzenia pasażerów [%d..%d] ms.",
                        cfg->spawn_min_ms, cfg->spawn_max_ms);
        return -1;
    }
    if (cfg->bike_percent < 0 || cfg->bike_percent > 100) {
        metro_error_msg("Procent pasażerów z rowerem=%d poza zakresem [0..100].",
                        cfg->bike_percent);
        return -1;
    }
    if (cfg->child_percent < 0 || cfg->child_percent > 100) {
        metro_error_msg("Procent dorosłych z dzieckiem=%d poza zakresem [0..100].",
                        cfg->child_percent);
        return -1;
    }
    if (cfg->vip_permille < 0 || cfg->vip_permille > 1000) {
        metro_error_msg("Promile VIP=%d poza zakresem [0..1000].",
                        cfg->vip_permille);
        return -1;
    }

    return 0;
}

/**
 * Wypisuje bieżącą konfigurację symulacji na stdout w czytelnym bloku.
 */
void metro_print_config(const SimConfig *cfg) {
    if (cfg == NULL) {
        return;
    }
    printf("=== Konfiguracja symulacji METRO ===\n");
    printf("  Flota (N):              %d pociągów\n", cfg->num_trains);
    printf("  Pojemność (P / R):      %d pasażerów, maks. %d rowerów\n",
           cfg->train_capacity_p, cfg->bike_capacity_r);
    printf("  Odjazd co (T):          %d s\n", cfg->depart_interval_sec);
    printf("  Czas kursu A / B:       %d-%d s / %d-%d s\n",
           cfg->trip_a_min_sec, cfg->trip_a_max_sec,
           cfg->trip_b_min_sec, cfg->trip_b_max_sec);
    printf("  Pasażerowie (łączn./akt.): %d / maks. %d naraz\n",
           cfg->total_passengers, cfg->max_concurrent_proc);
    printf("  Napływ pasażerów:       %d-%d ms\n",
           cfg->spawn_min_ms, cfg->spawn_max_ms);
    printf("  Udziały (row./dz./VIP): %d%% / %d%% / %.1f%%\n",
           cfg->bike_percent, cfg->child_percent, cfg->vip_permille / 10.0);
    printf("====================================\n");
}

/**
 * Wypisuje instrukcję użycia programu wraz z dopuszczalnymi zakresami flag CLI.
 */
void metro_print_usage(const char *prog_name) {
    const char *name = (prog_name != NULL) ? prog_name : "./metro";
    printf("Użycie: %s [opcje]\n", name);
    printf("  -n <1..%d>   liczba pociągów N\n", METRO_MAX_TRAINS);
    printf("  -p <1..%d>  pojemność pociągu P\n", METRO_MAX_CAPACITY_P);
    printf("  -r <0..%d>    liczba miejsc na rowery R\n", METRO_MAX_CAPACITY_P);
    printf("  -t <1..%d> czas między odjazdami T [s]\n", METRO_MAX_TIME_SEC);
    printf("  -m <1..%d> łączna liczba pasażerów\n", METRO_MAX_PASSENGERS);
    printf("  -c <1..%d>  limit jednoczesnych procesów pasażerów\n", METRO_MAX_CONCURRENT);
    printf("  -b <0..100>  procent pasażerów z rowerem\n");
    printf("  -v <0..1000> promile pasażerów VIP (5 = 0,5%%)\n");
    printf("  -f <0..%d> auto-SIGUSR1 (wymuszony odjazd) co N s (0 = wyłącz.)\n",
           METRO_MAX_TIME_SEC);
    printf("  -d <0..%d> auto-SIGUSR2 (zamknięcie stacji) po N s (0 = wyłącz.)\n",
           METRO_MAX_TIME_SEC);
    printf("  -x           nie uruchamiaj generatora pasażerów (tryb testowy)\n");
    printf("  -h           wyświetla tę pomoc\n");
}
