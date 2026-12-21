#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "ticket.h"
#include "common.h"
#include "ipc.h"

#include <errno.h>
#include <string.h>
#include <sys/msg.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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

static int reg_ensure_parent_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return 0;
    }

    size_t dir_len = (size_t)(slash - path);
    if (dir_len >= 256) {
        metro_error_msg("Zbyt długa ścieżka katalogu rejestru kasy.");
        return -1;
    }

    char dir[256];
    memcpy(dir, path, dir_len);
    dir[dir_len] = '\0';

    errno = 0;
    if (mkdir(dir, 0700) == -1 && errno != EEXIST) {
        metro_warn("mkdir(registry dir)");
        return -1;
    }
    return 0;
}

static int reg_write_all(int fd, const char *buf, size_t len) {
    size_t total = 0;
    while (total < len) {
        errno = 0;
        ssize_t n = write(fd, buf + total, len - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        total += (size_t)n;
    }
    return 0;
}

void ticket_registry_reset(TicketRegistry *reg) {
    if (reg == NULL) {
        return;
    }
    reg->fd = -1;
}

int ticket_registry_init(TicketRegistry *reg, const char *path) {
    if (reg == NULL) {
        metro_error_msg("ticket_registry_init: przekazano NULL.");
        return -1;
    }

    ticket_registry_reset(reg);
    const char *target = (path != NULL && path[0] != '\0') ? path : METRO_REGISTRY_FILE;
    if (reg_ensure_parent_dir(target) == -1) {
        return -1;
    }

    errno = 0;
    int fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, METRO_IPC_PERMS);
    if (fd == -1) {
        metro_warn("open(kasa registry)");
        return -1;
    }

    errno = 0;
    if (fchmod(fd, METRO_IPC_PERMS) == -1) {
        metro_warn("fchmod(kasa registry)");
        close(fd);
        return -1;
    }

    const char *header =
        "# Rejestr kasy metra (Temat 11)\n"
        "# czas;status;typ;oplata;pid;kierunek;wiek;opiekun;miejsca;rower;bilet_id;powod\n";
    if (reg_write_all(fd, header, strlen(header)) == -1) {
        metro_warn("write(kasa registry header)");
        close(fd);
        return -1;
    }

    reg->fd = fd;
    return 0;
}

int ticket_registry_record(TicketRegistry *reg, const TicketReqMsg *req,
                           const TicketRespMsg *resp) {
    if (reg == NULL || reg->fd < 0 || req == NULL || resp == NULL) {
        return -1;
    }

    struct timespec ts;
    errno = 0;
    if (clock_gettime(CLOCK_REALTIME, &ts) == -1) {
        ts.tv_sec = 0;
        ts.tv_nsec = 0;
    }
    struct tm tm_buf;
    if (localtime_r(&ts.tv_sec, &tm_buf) == NULL) {
        memset(&tm_buf, 0, sizeof(tm_buf));
    }

    int is_vip = (req->mtype == MSG_TICKET_REQ_VIP || req->is_vip != 0);
    const char *status = resp->approved ? "ZAREJESTROWANO" : "ODMOWA";
    const char *type_str = is_vip ? "VIP" : "STANDARD";
    const char *pay_str = resp->approved ? (is_vip ? "0PLN_WCZESNIEJ" : "OPLACONO") : "-";
    const char *dir_str = (req->direction == DIR_A || req->direction == DIR_B)
                          ? metro_dir_str(req->direction) : "?";

    char line[256];
    int n = snprintf(line, sizeof(line),
                     "%02d:%02d:%02d.%03ld;%s;%s;%s;%ld;%s;%d;%d;%d;%d;%d;%s\n",
                     tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                     ts.tv_nsec / 1000000L,
                     status, type_str, pay_str,
                     (long)req->passenger_pid, dir_str,
                     req->age, req->has_guardian,
                     req->seats_needed, req->has_bike,
                     resp->ticket_id, ticket_reason_str(resp->reason));
    if (n < 0) {
        return -1;
    }

    size_t len = ((size_t)n < sizeof(line)) ? (size_t)n : (sizeof(line) - 1);
    line[sizeof(line) - 2] = (len == sizeof(line) - 1) ? '\n' : line[sizeof(line) - 2];

    if (reg_write_all(reg->fd, line, len) == -1) {
        metro_warn("write(kasa registry)");
        return -1;
    }
    return 0;
}

void ticket_registry_close(TicketRegistry *reg) {
    if (reg == NULL) {
        return;
    }
    if (reg->fd != -1) {
        errno = 0;
        if (close(reg->fd) == -1) {
            metro_warn("close(kasa registry)");
        }
    }
    ticket_registry_reset(reg);
}
