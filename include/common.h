#ifndef COMMON_H
#define COMMON_H

#include "metro.h"

/**
 * Zgłasza błąd krytyczny wywołania systemowego (używa errno i perror())
 * oraz przerywa bieżący proces kodem EXIT_FAILURE.
 */
void metro_fatal(const char *ctx);

/**
 * Wypisuje ostrzeżenie dotyczące wywołania systemowego (errno i perror())
 * bez kończenia działania procesu.
 */
void metro_warn(const char *ctx);

/**
 * Wypisuje czytelny komunikat błędu walidacji/użytkownika na stderr.
 */
void metro_error_msg(const char *fmt, ...);

/**
 * Generuje klucz IPC System V za pomocą ftok() na bazie METRO_KEY_FILE.
 * W razie błędu kończy proces przez metro_fatal().
 */
key_t metro_make_key(int proj_id);

/**
 * Wypełnia strukturę konfiguracyjną bezpiecznymi wartościami domyślnymi.
 */
void metro_config_defaults(SimConfig *cfg);

/**
 * Zwraca tekstową nazwę kierunku ("A" lub "B").
 */
const char *metro_dir_str(MetroDirection dir);

/**
 * Bezpiecznie parsuje liczbę całkowitą z napisu (strtol + sprawdzanie zakresu
 * i przepełnienia). Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int metro_parse_int(const char *str, int min_val, int max_val, int *out);

/**
 * Waliduje wszystkie parametry symulacji (zwraca 0 gdy OK, -1 przy błędzie).
 * W razie nieprawidłowych danych wypisuje komunikat diagnostyczny na stderr.
 */
int metro_validate_config(const SimConfig *cfg);

/**
 * Wypisuje aktualne parametry symulacji w czytelnej formie.
 */
void metro_print_config(const SimConfig *cfg);

/**
 * Wypisuje instrukcję użycia programu głównego metro.
 */
void metro_print_usage(const char *prog_name);

#endif /* COMMON_H */
