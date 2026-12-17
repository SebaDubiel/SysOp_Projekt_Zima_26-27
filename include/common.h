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

#endif /* COMMON_H */
