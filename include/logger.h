#ifndef LOGGER_H
#define LOGGER_H

#include "metro.h"

#include <stddef.h>

#if defined(__GNUC__) || defined(__clang__)
#define METRO_PRINTF_FMT(fmt_idx, arg_idx) \
    __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define METRO_PRINTF_FMT(fmt_idx, arg_idx)
#endif

/** Poziomy wpisów w raporcie symulacji. */
typedef enum {
    LOG_INFO = 0,       /**< Zwykłe informacje techniczne */
    LOG_EVENT,          /**< Zdarzenia symulacji (odjazdy, wsiadanie, bilety) */
    LOG_VIP,            /**< Obsługa pasażerów VIP poza kolejką */
    LOG_SIGNAL,         /**< Sygnały zawiadowcy (SIGUSR1, SIGUSR2) */
    LOG_WARN,           /**< Ostrzeżenia lub odmowy (np. brak biletu) */
    LOG_ERROR           /**< Błędy systemowe lub nieprawidłowe stany */
} LogLevel;

/** Uchwyt loggera używany przez proces główny i procesy potomne. */
typedef struct {
    int fd;             /**< Deskryptor pliku logów (-1 gdy zamknięty) */
    int sem_id;         /**< ID zestawu semaforów (SEM_LOG_MUTEX) lub -1 */
    int echo_stdout;    /**< 1 = dubluj wpisy na stdout */
    int use_color;      /**< 1 = koloruj wyjście na terminalu (nie w pliku) */
    char role[32];      /**< Etykieta procesu, np. "METRO", "KASA" */
} MetroLogger;

/** Zeruje uchwyt loggera (fd = -1, sem_id = -1). */
void logger_reset(MetroLogger *log);

/**
 * Inicjalizuje logger w procesie głównym (metro): tworzy katalog nadrzędny
 * (np. logs/ z prawami 0700) i otwiera/czyści plik raportu (prawa 0600).
 * Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int logger_init(MetroLogger *log, int sem_id, const char *role,
                const char *path, int echo_stdout);

/**
 * Dołącza istniejący plik raportu w trybie O_APPEND w procesach potomnych.
 * Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int logger_attach(MetroLogger *log, int sem_id, const char *role,
                  const char *path, int echo_stdout);

/** Zamyka deskryptor pliku logów i zeruje uchwyt. */
void logger_close(MetroLogger *log);

/**
 * Zapisuje pojedynczą linię z dokładnością do milisekund, etykietą procesu i PID
 * pod ochroną SEM_LOG_MUTEX. Zwraca 0 lub -1 przy błędzie.
 */
int logger_log(MetroLogger *log, LogLevel level, const char *fmt, ...)
    METRO_PRINTF_FMT(3, 4);

/** Włącza (enable != 0) lub wyłącza (0) kolorowanie wpisów na stdout. */
void logger_set_color(MetroLogger *log, int enable);

/** Zapisuje nagłówek raportu symulacji oraz przyjęte parametry konfiguracji. */
void logger_write_header(MetroLogger *log, const SimConfig *cfg);

/**
 * Zapisuje podsumowanie końcowe symulacji ze statystyk StationShm.
 * Wywoływać pod SEM_SHM_MUTEX (kolejność blokad: SEM_SHM_MUTEX -> SEM_LOG_MUTEX)
 * lub po zakończeniu wszystkich procesów potomnych.
 */
void logger_write_summary(MetroLogger *log, const StationShm *shm);

#endif /* LOGGER_H */
