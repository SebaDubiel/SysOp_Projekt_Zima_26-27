#ifndef TICKET_H
#define TICKET_H

#include "metro.h"

/** Zwraca tekstowy opis kodu wyniku obsługi w kasie (enum MetroTicketReason). */
const char *ticket_reason_str(int reason);

/**
 * Sprawdza poprawność pól technicznych żądania biletu (PID > 0, kierunek A/B,
 * wiek, liczba miejsc 1..2, flagi binarne). Nie ocenia reguły wieku < 8 lat.
 * Zwraca 0 gdy poprawne lub -1 przy błędnych danych.
 */
int ticket_validate_request(const TicketReqMsg *req);

/**
 * Odbiera żądanie do kasy z priorytetem dla VIP i bez busy waiting:
 *  1) nieblokująco sprawdza MSG_TICKET_REQ_VIP (IPC_NOWAIT),
 *  2) przy ENOMSG blokująco czeka na dowolne żądanie (mtype = -MSG_TICKET_REQ_VIP).
 * Zwraca 0 przy sukcesie lub -1 przy błędzie/przerwaniu (zachowuje errno).
 */
int ticket_recv_request_vip_first(int msg_id, TicketReqMsg *req);

/**
 * Wysyła odpowiedź kasy na prywatny kanał pasażera
 * (mtype = METRO_MSG_RESP_OFFSET + passenger_pid).
 * Zwraca 0 przy sukcesie lub -1 przy błędzie (zachowuje errno).
 */
int ticket_send_response(int msg_id, pid_t passenger_pid,
                         const TicketRespMsg *resp);

/**
 * Funkcja kliencka (dla procesu pasazer i testów): aktualizuje liczniki kolejki
 * w pamięci dzielonej pod SEM_SHM_MUTEX, wysyła żądanie i blokująco odbiera
 * odpowiedź kasy. Zwraca 0 przy sukcesie lub -1 przy błędzie.
 */
int ticket_request_from_kasa(int msg_id, int sem_id, StationShm *shm,
                             const TicketReqMsg *req, TicketRespMsg *resp);

/** Uchwyt rejestru osób obsługiwanych przez kasę (logs/kasa_rejestr.log). */
typedef struct {
    int fd; /**< Deskryptor pliku rejestru (-1 gdy zamknięty) */
} TicketRegistry;

/** Zeruje uchwyt rejestru. */
void ticket_registry_reset(TicketRegistry *reg);

/**
 * Otwiera/czyści plik rejestru z minimalnymi prawami 0600 (tworzy katalog
 * nadrzędny 0700 jeśli brak). Zwraca 0 lub -1 przy błędzie.
 */
int ticket_registry_init(TicketRegistry *reg, const char *path);

/** Dopisuje wpis o pasażerze (PID, kierunek, wiek, VIP/STD, status, bilet). */
int ticket_registry_record(TicketRegistry *reg, const TicketReqMsg *req,
                           const TicketRespMsg *resp);

/** Zamyka deskryptor pliku rejestru. */
void ticket_registry_close(TicketRegistry *reg);

#endif /* TICKET_H */
