#ifndef METRO_H
#define METRO_H

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include <sys/types.h>
#include <sys/ipc.h>

/* =========================================================================
 * Stałe systemowe, prawa dostępu i klucze IPC (System V)
 * ========================================================================= */

/** Plik kotwiczący dla ftok() — katalog repozytorium (bezpieczny na torusie). */
#define METRO_KEY_FILE          "."

/** Identyfikatory projektów dla ftok() — osobne dla każdego zasobu IPC. */
#define METRO_PROJ_SHM          'M'
#define METRO_PROJ_SEM          'S'
#define METRO_PROJ_MSG_TICKET   'T'
#define METRO_PROJ_MSG_BOARD    'B'

/** Minimalne prawa dostępu do tworzonych obiektów IPC i logów (rw-------). */
#define METRO_IPC_PERMS         0600

/** Domyślna ścieżka pliku z raportem/logami symulacji. */
#define METRO_LOG_FILE          "logs/metro.log"

/** Ścieżka pliku rejestru pasażerów prowadzonego przez kasę. */
#define METRO_REGISTRY_FILE     "logs/kasa_rejestr.log"

/* =========================================================================
 * Limity bezpieczeństwa i stałe domenowe (Temat 11 — Metro)
 * ========================================================================= */

#define METRO_MAX_TRAINS        32      /**< Maksymalna liczba pociągów (N) */
#define METRO_MAX_CAPACITY_P    500     /**< Maksymalna pojemność pociągu (P) */
#define METRO_MAX_PASSENGERS    2000    /**< Górny limit pasażerów w jednym biegu */
#define METRO_MAX_CONCURRENT    200     /**< Limit jednoczesnych procesów pasażerów */
#define METRO_MAX_TIME_SEC      3600    /**< Maksymalny pojedynczy interwał [s] */

#define METRO_NUM_ENTRANCES     3       /**< 0,1: bagaż podręczny; 2: rowery */
#define METRO_ENTRANCE_BAG_1    0       /**< Wejście nr 1 — bagaż podręczny */
#define METRO_ENTRANCE_BAG_2    1       /**< Wejście nr 2 — bagaż podręczny */
#define METRO_ENTRANCE_BIKE     2       /**< Wejście nr 3 — pasażerowie z rowerami */

#define METRO_CHILD_AGE_LIMIT   8       /**< Poniżej 8 lat wymagany opiekun dorosły */
#define METRO_MAX_AGE           100     /**< Maksymalny losowany wiek pasażera */
#define METRO_VIP_PERMILLE      5       /**< Ok. 0,5% pasażerów VIP na kierunek */

/** Offset dla prywatnych odpowiedzi mtype (unika kolizji z niskimi PID). */
#define METRO_MSG_RESP_OFFSET   1000L

/** Sygnały sterujące zawiadowcy. */
#define METRO_SIG_FORCE_DEPART  SIGUSR1 /**< Sygnał 1: odjazd z niepełnym składem */
#define METRO_SIG_CLOSE_STATION SIGUSR2 /**< Sygnał 2: zamknięcie stacji */

/* =========================================================================
 * Indeksy semaforów w zestawie System V
 * ========================================================================= */

enum MetroSemIndex {
    SEM_SHM_MUTEX = 0,      /**< Binarny muteks chroniący pamięć dzieloną */
    SEM_LOG_MUTEX,          /**< Binarny muteks chroniący zapis do pliku logów */
    SEM_ENTRANCE_0,         /**< Wejście nr 1 (1 osoba jednocześnie) */
    SEM_ENTRANCE_1,         /**< Wejście nr 2 (1 osoba jednocześnie) */
    SEM_ENTRANCE_2,         /**< Wejście nr 3 — rowery (1 osoba jednocześnie) */
    SEM_PLATFORM_READY,     /**< Powiadomienie o podstawieniu pociągu */
    SEM_TRAIN_DEPART,       /**< Budzenie maszynisty na odjazd */
    SEM_STATION_CAPACITY,   /**< Limit jednoczesnych procesów pasażerów */
    SEM_COUNT               /**< Łączna liczba semaforów w zestawie */
};

/* =========================================================================
 * Typy wyliczeniowe
 * ========================================================================= */

/** Kierunek odjazdu pociągu metra. */
typedef enum {
    DIR_A = 0,
    DIR_B = 1
} MetroDirection;

/** Aktualny stan pojedynczego składu metra. */
typedef enum {
    TRAIN_WAITING = 0,      /**< Oczekuje na wolny peron */
    TRAIN_BOARDING = 1,     /**< Stoi przy peronie i przyjmuje pasażerów */
    TRAIN_DEPARTING = 2,    /**< Zamyka drzwi (czeka na puste wejścia) */
    TRAIN_IN_TRANSIT = 3,   /**< W trasie (A lub B), powrót po czasie Ti */
    TRAIN_FINISHED = 4      /**< Zakończył pracę po zamknięciu stacji */
} MetroTrainState;

/** Typy komunikatów w kolejkach System V (pole mtype musi być > 0). */
enum MetroMsgType {
    MSG_TICKET_REQ = 1,     /**< Pasażer -> Kasa (bilet i rejestracja) */
    MSG_TICKET_REQ_VIP = 2, /**< Pasażer VIP -> Kasa (bez opłaty, priorytet) */
    MSG_BOARD_REQ = 3,      /**< Pasażer -> Maszynista (okazanie biletu) */
    MSG_BOARD_REQ_VIP = 4,  /**< Pasażer VIP -> Maszynista (poza kolejką) */
    MSG_TRAIN_READY = 5     /**< Maszynista -> Zawiadowca (status składu) */
};

/* =========================================================================
 * Struktury konfiguracyjne i pamięci dzielonej
 * ========================================================================= */

/** Konfiguracja uruchomieniowa symulacji. */
typedef struct {
    int num_trains;             /**< N: liczba pociągów we flocie */
    int train_capacity_p;       /**< P: maks. liczba pasażerów w pociągu */
    int bike_capacity_r;        /**< R: maks. liczba rowerów w pociągu */
    int depart_interval_sec;    /**< T: odstęp między odjazdami [s] */
    int trip_a_min_sec;         /**< Min. czas kursu w kierunku A [s] */
    int trip_a_max_sec;         /**< Maks. czas kursu w kierunku A [s] */
    int trip_b_min_sec;         /**< Min. czas kursu w kierunku B [s] */
    int trip_b_max_sec;         /**< Maks. czas kursu w kierunku B [s] */
    int total_passengers;       /**< Łączna liczba generowanych pasażerów */
    int max_concurrent_proc;    /**< Limit jednoczesnych procesów pasażerów */
    int spawn_min_ms;           /**< Min. odstęp przyjścia pasażera [ms] */
    int spawn_max_ms;           /**< Maks. odstęp przyjścia pasażera [ms] */
    int bike_percent;           /**< Odsetek pasażerów z rowerem [0..100] */
    int child_percent;          /**< Odsetek dorosłych z dzieckiem < 8 lat [0..100] */
    int vip_permille;           /**< Promile VIP na kierunek (5 = 0,5%) */
} SimConfig;

/** Stan pojedynczego składu w tablicy pamięci dzielonej. */
typedef struct {
    int id;                     /**< Numer składu (0..N-1) */
    pid_t pid;                  /**< PID procesu maszynisty */
    MetroTrainState state;      /**< Aktualny stan pociągu */
    MetroDirection direction;   /**< Bieżący kierunek kursu */
    int passengers;             /**< Pasażerowie aktualnie w składzie */
    int bikes;                  /**< Rowery aktualnie w składzie */
    int trips_completed;        /**< Liczba ukończonych kursów */
    int total_carried;          /**< Łącznie przewiezionych pasażerów */
} TrainInfo;

/**
 * Główny segment pamięci dzielonej stacji metra.
 * Dostęp współbieżny chroni semafor SEM_SHM_MUTEX.
 */
typedef struct {
    SimConfig cfg;

    /* Flagi cyklu życia symulacji */
    int simulation_running;                     /**< 1 = trwa, 0 = koniec */
    int station_open;                           /**< 1 = otwarta, 0 = sygnał 2 */
    int force_depart;                           /**< 1 = sygnał 1 dla składu */

    /* Stan peronu i stojącego pociągu */
    int current_train_idx;                      /**< Indeks składu lub -1 */
    MetroDirection current_dir;                 /**< Ogłoszony kierunek */
    int passengers_on_board;                    /**< Osoby w stojącym składzie */
    int bikes_on_board;                         /**< Rowery w stojącym składzie */

    /* Stan trzech wejść do pociągu (kontrola przed odjazdem) */
    int entrances_busy[METRO_NUM_ENTRANCES];    /**< 1 = osoba w progu wejścia */
    int entrance_queue[METRO_NUM_ENTRANCES];    /**< Długości kolejek 0, 1, 2 */

    /* Kolejki przy kasie i na peronie */
    int kasa_queue_len;
    int kasa_vip_waiting;
    int waiting_platform_a;
    int waiting_platform_b;
    int waiting_bikes_a;
    int waiting_bikes_b;
    int vip_waiting_train;

    /* Statystyki i ewidencja zakończenia */
    int next_ticket_id;
    int passengers_spawned;
    int passengers_registered;
    int passengers_boarded;
    int passengers_delivered;
    int passengers_rejected;
    int active_passengers;
    int trains_active;

    /* PID-y procesów sterujących */
    pid_t pid_metro;
    pid_t pid_zawiadowca;
    pid_t pid_kasa;

    /* Flota N pociągów */
    TrainInfo trains[METRO_MAX_TRAINS];
} StationShm;

/* =========================================================================
 * Struktury komunikatów kolejek System V
 * ========================================================================= */

/** Kody wyniku obsługi żądania w kasie (pole TicketRespMsg.reason). */
enum MetroTicketReason {
    TICKET_OK = 0,              /**< Bilet wydany lub VIP zarejestrowany */
    TICKET_ERR_CLOSED = 1,      /**< Stacja zamknięta (po SIGUSR2) */
    TICKET_ERR_NO_GUARDIAN = 2, /**< Dziecko poniżej 8 lat bez opiekuna */
    TICKET_ERR_INVALID = 3      /**< Niepoprawne dane w żądaniu */
};

/** Żądanie biletu lub rejestracji wysyłane z pasażera do kasy. */
typedef struct {
    long mtype;                 /**< MSG_TICKET_REQ lub MSG_TICKET_REQ_VIP */
    pid_t passenger_pid;
    MetroDirection direction;
    int age;
    int has_guardian;           /**< 1 = dziecko ma opiekuna dorosłego */
    int seats_needed;           /**< 1 = solo, 2 = dorosły + dziecko < 8 lat */
    int has_bike;               /**< 1 = pasażer z rowerem */
    int is_vip;                 /**< 1 = wcześniej kupiony bilet VIP */
} TicketReqMsg;

/** Odpowiedź kasy (mtype = METRO_MSG_RESP_OFFSET + passenger_pid). */
typedef struct {
    long mtype;
    int approved;               /**< 1 = OK, 0 = odmowa */
    int ticket_id;              /**< Unikalny numer biletu (> 0) */
    int reason;                 /**< 0..3 wg MetroTicketReason */
} TicketRespMsg;

/** Prośba o wejście do pociągu kierowana do maszynisty. */
typedef struct {
    long mtype;                 /**< MSG_BOARD_REQ lub MSG_BOARD_REQ_VIP */
    pid_t passenger_pid;
    int ticket_id;              /**< 0 = brak biletu (scenariusz odmowy) */
    MetroDirection direction;
    int seats_needed;           /**< 1 lub 2 (dziecko zajmuje osobne miejsce) */
    int has_bike;               /**< 1 = wejście rowerowe nr 3 */
    int is_vip;                 /**< 1 = wejście poza kolejką */
    int entrance_idx;           /**< 0, 1 lub 2 */
} BoardReqMsg;

/** Odpowiedź maszynisty (mtype = METRO_MSG_RESP_OFFSET + passenger_pid). */
typedef struct {
    long mtype;
    int boarded;                /**< 1 = wpuszczony, 0 = poczekaj / odrzucono */
    int train_id;
    int reject_reason;          /**< 0=OK, 1=brak biletu, 2=kierunek, 3=brak miejsc, 4=zamkn., 5=odjazd */
} BoardRespMsg;

#define TICKET_REQ_SIZE     (sizeof(TicketReqMsg) - sizeof(long))
#define TICKET_RESP_SIZE    (sizeof(TicketRespMsg) - sizeof(long))
#define BOARD_REQ_SIZE      (sizeof(BoardReqMsg) - sizeof(long))
#define BOARD_RESP_SIZE     (sizeof(BoardRespMsg) - sizeof(long))

#endif /* METRO_H */
