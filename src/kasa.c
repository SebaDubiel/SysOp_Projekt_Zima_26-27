#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"
#include "ipc.h"
#include "logger.h"
#include "metro.h"
#include "signals.h"
#include "ticket.h"

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct {
    int served_total;
    int approved_std;
    int approved_vip;
    int rejected_closed;
    int rejected_child;
    int rejected_invalid;
} KasaStats;

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    if (signals_install_shutdown_handlers() == -1) {
        return EXIT_FAILURE;
    }

    MetroIpc ipc;
    if (ipc_attach_all(&ipc) == -1) {
        return EXIT_FAILURE;
    }

    MetroLogger logger;
    if (logger_attach(&logger, ipc.sem_id, "KASA", METRO_LOG_FILE, 1) == -1) {
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    TicketRegistry registry;
    if (ticket_registry_init(&registry, METRO_REGISTRY_FILE) == -1) {
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(lock SEM_SHM_MUTEX)");
        ticket_registry_close(&registry);
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    ipc.shm->pid_kasa = getpid();

    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        metro_warn("semop(unlock SEM_SHM_MUTEX)");
        ticket_registry_close(&registry);
        logger_close(&logger);
        ipc_detach_all(&ipc);
        return EXIT_FAILURE;
    }

    logger_log(&logger, LOG_INFO,
               "Kasa biletowa uruchomiona (rejestr=%s, prawa 0600).",
               METRO_REGISTRY_FILE);

    KasaStats stats = {0, 0, 0, 0, 0, 0};

    while (!signals_stop_requested()) {
        TicketReqMsg req;
        if (ticket_recv_request_vip_first(ipc.msg_ticket_id, &req) == -1) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EIDRM || errno == EINVAL) {
                break;
            }
            metro_warn("msgrcv(ticket)");
            break;
        }

        int req_valid = (ticket_validate_request(&req) == 0);
        int req_is_vip = (req.mtype == MSG_TICKET_REQ_VIP || req.is_vip != 0);

        TicketRespMsg resp = {0, 0, 0, TICKET_ERR_INVALID};

        if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno == EIDRM || errno == EINVAL) {
                break;
            }
            metro_warn("semop(lock SEM_SHM_MUTEX)");
            break;
        }

        if (ipc.shm->kasa_queue_len > 0) {
            ipc.shm->kasa_queue_len--;
        }
        if (req_is_vip && ipc.shm->kasa_vip_waiting > 0) {
            ipc.shm->kasa_vip_waiting--;
        }

        if (!req_valid) {
            resp.approved = 0;
            resp.ticket_id = 0;
            resp.reason = TICKET_ERR_INVALID;
            ipc.shm->passengers_rejected++;
            stats.rejected_invalid++;
        } else if (!ipc.shm->station_open) {
            resp.approved = 0;
            resp.ticket_id = 0;
            resp.reason = TICKET_ERR_CLOSED;
            ipc.shm->passengers_rejected += req.seats_needed;
            stats.rejected_closed++;
        } else if (req.age < METRO_CHILD_AGE_LIMIT && !req.has_guardian) {
            resp.approved = 0;
            resp.ticket_id = 0;
            resp.reason = TICKET_ERR_NO_GUARDIAN;
            ipc.shm->passengers_rejected += req.seats_needed;
            stats.rejected_child++;
        } else {
            resp.approved = 1;
            resp.ticket_id = ipc.shm->next_ticket_id++;
            resp.reason = TICKET_OK;
            ipc.shm->passengers_registered += req.seats_needed;
            if (req_is_vip) {
                stats.approved_vip++;
            } else {
                stats.approved_std++;
            }
        }

        stats.served_total++;

        if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
            if (errno == EIDRM || errno == EINVAL) {
                break;
            }
            metro_warn("semop(unlock SEM_SHM_MUTEX)");
            break;
        }

        ticket_registry_record(&registry, &req, &resp);

        if (resp.approved) {
            if (req_is_vip) {
                logger_log(&logger, LOG_VIP,
                           "VIP pid=%ld zarejestrowany bez oplaty (bilet=#%d, kier=%s, miejsca=%d, rower=%d).",
                           (long)req.passenger_pid, resp.ticket_id,
                           metro_dir_str(req.direction), req.seats_needed, req.has_bike);
            } else {
                logger_log(&logger, LOG_EVENT,
                           "Sprzedano bilet #%d: pid=%ld, kier=%s, wiek=%d, miejsca=%d, rower=%d.",
                           resp.ticket_id, (long)req.passenger_pid,
                           metro_dir_str(req.direction), req.age,
                           req.seats_needed, req.has_bike);
            }
        } else {
            logger_log(&logger, LOG_WARN,
                       "Odmowa w kasie: pid=%ld, powod=%s.",
                       (long)req.passenger_pid, ticket_reason_str(resp.reason));
        }

        if (req.passenger_pid > 0) {
            if (ticket_send_response(ipc.msg_ticket_id, req.passenger_pid, &resp) == -1) {
                if (errno == EIDRM || errno == EINVAL || errno == EINTR) {
                    break;
                }
                metro_warn("msgsnd(ticket response)");
            }
        }
    }

    logger_log(&logger, LOG_INFO,
               "Kasa konczy prace (sygnal=%d, obsluzono=%d, std=%d, vip=%d, odmowa_zamkn=%d, odmowa_dziecko=%d, odmowa_dane=%d).",
               signals_last_stop_signal(), stats.served_total,
               stats.approved_std, stats.approved_vip,
               stats.rejected_closed, stats.rejected_child, stats.rejected_invalid);

    ticket_registry_close(&registry);
    logger_close(&logger);
    ipc_detach_all(&ipc);
    return EXIT_SUCCESS;
}
