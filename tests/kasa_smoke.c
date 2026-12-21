#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "metro.h"
#include "ticket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int check_case(const MetroIpc *ipc, const char *name,
                      const TicketReqMsg *req, int exp_approved, int exp_reason) {
    TicketRespMsg resp;
    if (ticket_request_from_kasa(ipc->msg_ticket_id, ipc->sem_id, ipc->shm,
                                 req, &resp) == -1) {
        metro_warn(name);
        printf("[FAIL] %s (błąd IPC)\n", name);
        return 0;
    }

    int ok = (resp.approved == exp_approved) && (resp.reason == exp_reason);
    if (exp_approved && resp.ticket_id <= 0) {
        ok = 0;
    }

    printf("[%s] %s -> approved=%d ticket_id=%d reason=%s\n",
           ok ? "OK" : "FAIL", name, resp.approved, resp.ticket_id,
           ticket_reason_str(resp.reason));
    return ok;
}

int main(void) {
    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        metro_error_msg("Uruchom najpierw ./bin/metro w pierwszym terminalu.");
        return EXIT_FAILURE;
    }

    int passed = 0;
    const int total = 5;
    pid_t self = getpid();
    TicketReqMsg req;

    /* 1. Dorosły z bagażem, kierunek A */
    memset(&req, 0, sizeof(req));
    req.passenger_pid = self;
    req.direction = DIR_A;
    req.age = 30;
    req.seats_needed = 1;
    passed += check_case(&ipc, "1. Dorosly (A, bagaz)", &req, 1, TICKET_OK);

    /* 2. Dziecko < 8 lat bez opiekuna -> odmowa */
    memset(&req, 0, sizeof(req));
    req.passenger_pid = self;
    req.direction = DIR_A;
    req.age = 6;
    req.has_guardian = 0;
    req.seats_needed = 1;
    passed += check_case(&ipc, "2. Dziecko 6 lat bez opiekuna", &req,
                         0, TICKET_ERR_NO_GUARDIAN);

    /* 3. Dziecko < 8 lat z opiekunem + rower, kierunek B */
    memset(&req, 0, sizeof(req));
    req.passenger_pid = self;
    req.direction = DIR_B;
    req.age = 7;
    req.has_guardian = 1;
    req.seats_needed = 2;
    req.has_bike = 1;
    passed += check_case(&ipc, "3. Dziecko 7 lat z opiekunem (B, 2 miejsca, rower)",
                         &req, 1, TICKET_OK);

    /* 4. Pasażer VIP (bez opłaty), kierunek A */
    memset(&req, 0, sizeof(req));
    req.passenger_pid = self;
    req.direction = DIR_A;
    req.age = 42;
    req.seats_needed = 1;
    req.is_vip = 1;
    passed += check_case(&ipc, "4. VIP (A, wczesniejszy bilet)", &req, 1, TICKET_OK);

    /* 5. Stacja zamknięta (chwilowo station_open = 0) -> odmowa */
    int prev_open = 1;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
        prev_open = ipc.shm->station_open;
        ipc.shm->station_open = 0;
        ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
    }

    memset(&req, 0, sizeof(req));
    req.passenger_pid = self;
    req.direction = DIR_B;
    req.age = 25;
    req.seats_needed = 1;
    passed += check_case(&ipc, "5. Stacja zamknieta (po SIGUSR2)", &req,
                         0, TICKET_ERR_CLOSED);

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == 0) {
        ipc.shm->station_open = prev_open;
        ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX);
    }

    printf("Wynik: %d/%d testow kasy zaliczonych.\n", passed, total);
    ipc_detach_all(&ipc);
    return (passed == total) ? EXIT_SUCCESS : EXIT_FAILURE;
}
