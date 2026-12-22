#ifndef BOARDING_H
#define BOARDING_H

#include "metro.h"

/** Kody wyniku weryfikacji wsiadania (pole BoardRespMsg.reject_reason). */
enum MetroBoardReason {
    BOARD_OK = 0,               /**< Wpuszczony do pociągu */
    BOARD_ERR_NO_TICKET = 1,    /**< Brak ważnego biletu (ticket_id <= 0) */
    BOARD_ERR_WRONG_DIR = 2,    /**< Błędny kierunek stojącego składu */
    BOARD_ERR_NO_SPACE = 3,     /**< Brak miejsc na osoby lub rowery */
    BOARD_ERR_CLOSED = 4,       /**< Stacja zamknięta (po SIGUSR2) */
    BOARD_ERR_DEPARTING = 5,    /**< Skład zamyka drzwi lub nie stoi przy peronie */
    BOARD_ERR_INVALID = 6       /**< Niepoprawne dane techniczne w żądaniu */
};

/** Zwraca tekstowy opis kodu wyniku wsiadania (enum MetroBoardReason). */
const char *boarding_reason_str(int reason);

/**
 * Mapuje numer wejścia (0..2) na indeks semafora SEM_ENTRANCE_0..2.
 * Zwraca indeks semafora lub -1 dla błędnego numeru wejścia.
 */
int boarding_entrance_sem_index(int entrance_idx);

/**
 * Sprawdza poprawność techniczną żądania wsiadania (PID > 0, kierunek A/B,
 * liczba miejsc 1..2, flagi binarne, zgodność roweru z wejściem nr 3).
 * Nie odrzuca ticket_id <= 0 (to reguła domenowa -> BOARD_ERR_NO_TICKET).
 * Zwraca 0 gdy poprawne lub -1 przy błędnych danych.
 */
int boarding_validate_request(const BoardReqMsg *req);

/**
 * Odbiera żądanie wsiadania z priorytetem VIP i bez busy waiting:
 *  1) nieblokująco sprawdza MSG_BOARD_REQ_VIP (IPC_NOWAIT),
 *  2) przy ENOMSG blokująco czeka na mtype <= MSG_BOARD_REQ_VIP (3 lub 4).
 * Komunikaty MSG_TRAIN_READY (5) i odpowiedzi (>1000) pozostają nietknięte.
 * Zwraca 0 przy sukcesie lub -1 przy błędzie/EINTR (zachowuje errno).
 */
int boarding_recv_request_vip_first(int msg_id, BoardReqMsg *req);

/**
 * Wysyła odpowiedź maszynisty na prywatny kanał pasażera
 * (mtype = METRO_MSG_RESP_OFFSET + passenger_pid). Ponawia po EINTR.
 */
int boarding_send_response(int msg_id, pid_t passenger_pid,
                           const BoardRespMsg *resp);

/**
 * Wybiera wejście zgodnie z zasadą najkrótszej kolejki:
 *  - rower -> zawsze METRO_ENTRANCE_BIKE (2),
 *  - bagaż podręczny -> krótsze z wejść 0 i 1 (kolejka + osoba w progu).
 * Nie modyfikuje liczników w SHM (robi to boarding_request_train()).
 */
int boarding_choose_entrance(int sem_id, StationShm *shm, int has_bike,
                             int *out_entrance_idx);

/**
 * Funkcja kliencka (dla pasazera i testów): aktualizuje liczniki kolejki
 * na peronie pod SEM_SHM_MUTEX, wysyła prośbę o wejście i blokująco czeka
 * na odpowiedź maszynisty (zwraca -1 i EINTR przy sygnale).
 * Jeśli resp->boarded == 1, wywołujący MUSI wywołać boarding_cross_entrance().
 */
int boarding_request_train(int msg_id, int sem_id, StationShm *shm,
                           const BoardReqMsg *req, BoardRespMsg *resp);

/**
 * Fizyczne przejście pasażera przez jednoosobowe wejście (SEM_ENTRANCE_0..2).
 * Gwarantuje wyłączność progu, zdejmuje licznik entrances_busy[entrance_idx]
 * i budzi maszynistę (SEM_TRAIN_DEPART), gdy train jest w stanie TRAIN_DEPARTING
 * oraz wszystkie trzy wejścia są już puste.
 */
int boarding_cross_entrance(int sem_id, StationShm *shm, int entrance_idx,
                            int cross_ms);

#endif /* BOARDING_H */
