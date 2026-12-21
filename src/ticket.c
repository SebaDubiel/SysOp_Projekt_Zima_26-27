#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "ticket.h"
#include "common.h"
#include "ipc.h"

#include <errno.h>
#include <string.h>
#include <sys/msg.h>

const char *ticket_reason_str(int reason) {
    switch (reason) {
        case TICKET_OK:              return "OK";
        case TICKET_ERR_CLOSED:      return "STACJA_ZAMKNIETA";
        case TICKET_ERR_NO_GUARDIAN: return "DZIECKO_BEZ_OPIEKI";
        case TICKET_ERR_INVALID:     return "NIEPOPRAWNE_DANE";
        default:                     return "NIEZNANY";
    }
}

int ticket_validate_request(const TicketReqMsg *req) {
    if (req == NULL || req->passenger_pid <= 0) {
        return -1;
    }
    if (req->direction != DIR_A && req->direction != DIR_B) {
        return -1;
    }
    if (req->age < 0 || req->age > METRO_MAX_AGE) {
        return -1;
    }
    if (req->seats_needed < 1 || req->seats_needed > 2) {
        return -1;
    }
    if ((req->has_guardian != 0 && req->has_guardian != 1) ||
        (req->has_bike != 0 && req->has_bike != 1) ||
        (req->is_vip != 0 && req->is_vip != 1)) {
        return -1;
    }
    return 0;
}

/*
 * Pseudokod priorytetu VIP bez aktywnego czekania:
 *   jeżeli w kolejce czeka komunikat typu MSG_TICKET_REQ_VIP (IPC_NOWAIT):
 *       zwróć go natychmiast (priorytet przed zwykłą kolejką)
 *   w przeciwnym razie (ENOMSG):
 *       zaśnij w jądrze na msgrcv(msgtyp = -MSG_TICKET_REQ_VIP, flags = 0)
 *       aż pojawi się zwykłe żądanie (1) lub VIP (2)
 */
int ticket_recv_request_vip_first(int msg_id, TicketReqMsg *req) {
    if (req == NULL) {
        errno = EINVAL;
        return -1;
    }

    memset(req, 0, sizeof(*req));
    ssize_t n = ipc_msg_recv(msg_id, req, TICKET_REQ_SIZE,
                             MSG_TICKET_REQ_VIP, IPC_NOWAIT, 0);
    if (n >= 0) {
        if ((size_t)n != TICKET_REQ_SIZE) {
            errno = EMSGSIZE;
            return -1;
        }
        return 0;
    }
    if (errno != ENOMSG) {
        return -1;
    }

    memset(req, 0, sizeof(*req));
    n = ipc_msg_recv(msg_id, req, TICKET_REQ_SIZE,
                     -MSG_TICKET_REQ_VIP, 0, 0);
    if (n < 0) {
        return -1;
    }
    if ((size_t)n != TICKET_REQ_SIZE) {
        errno = EMSGSIZE;
        return -1;
    }
    return 0;
}

int ticket_send_response(int msg_id, pid_t passenger_pid,
                         const TicketRespMsg *resp) {
    if (resp == NULL || passenger_pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    TicketRespMsg out;
    memset(&out, 0, sizeof(out));
    out.mtype = METRO_MSG_RESP_OFFSET + (long)passenger_pid;
    out.approved = resp->approved;
    out.ticket_id = resp->ticket_id;
    out.reason = resp->reason;

    return ipc_msg_send(msg_id, &out, TICKET_RESP_SIZE, 0, 0);
}

int ticket_request_from_kasa(int msg_id, int sem_id, StationShm *shm,
                             const TicketReqMsg *req, TicketRespMsg *resp) {
    if (req == NULL || resp == NULL || shm == NULL || req->passenger_pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    TicketReqMsg payload;
    memset(&payload, 0, sizeof(payload));
    payload.mtype = req->is_vip ? MSG_TICKET_REQ_VIP : MSG_TICKET_REQ;
    payload.passenger_pid = req->passenger_pid;
    payload.direction = req->direction;
    payload.age = req->age;
    payload.has_guardian = req->has_guardian;
    payload.seats_needed = req->seats_needed;
    payload.has_bike = req->has_bike;
    payload.is_vip = req->is_vip;

    if (ipc_sem_lock(sem_id, SEM_SHM_MUTEX) == -1) {
        return -1;
    }
    shm->kasa_queue_len++;
    if (payload.is_vip) {
        shm->kasa_vip_waiting++;
    }
    if (ipc_sem_unlock(sem_id, SEM_SHM_MUTEX) == -1) {
        return -1;
    }

    if (ipc_msg_send(msg_id, &payload, TICKET_REQ_SIZE, 0, 0) == -1) {
        int saved_errno = errno;
        if (ipc_sem_lock(sem_id, SEM_SHM_MUTEX) == 0) {
            if (shm->kasa_queue_len > 0) {
                shm->kasa_queue_len--;
            }
            if (payload.is_vip && shm->kasa_vip_waiting > 0) {
                shm->kasa_vip_waiting--;
            }
            ipc_sem_unlock(sem_id, SEM_SHM_MUTEX);
        }
        errno = saved_errno;
        return -1;
    }

    memset(resp, 0, sizeof(*resp));
    long resp_type = METRO_MSG_RESP_OFFSET + (long)payload.passenger_pid;
    ssize_t n = ipc_msg_recv(msg_id, resp, TICKET_RESP_SIZE, resp_type, 0, 0);
    if (n < 0) {
        return -1;
    }
    if ((size_t)n != TICKET_RESP_SIZE) {
        errno = EMSGSIZE;
        return -1;
    }
    return 0;
}
