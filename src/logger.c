#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "logger.h"
#include "common.h"
#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int ensure_parent_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return 0;
    }

    size_t dir_len = (size_t)(slash - path);
    if (dir_len >= 256) {
        metro_error_msg("Zbyt długa ścieżka katalogu logów.");
        return -1;
    }

    char dir[256];
    memcpy(dir, path, dir_len);
    dir[dir_len] = '\0';

    errno = 0;
    if (mkdir(dir, 0700) == -1 && errno != EEXIST) {
        metro_warn("mkdir(log dir)");
        return -1;
    }
    return 0;
}

static int write_all(int fd, const char *buf, size_t len) {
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

static const char *level_name(LogLevel level) {
    switch (level) {
        case LOG_INFO:   return "INFO";
        case LOG_EVENT:  return "EVENT";
        case LOG_VIP:    return "VIP";
        case LOG_SIGNAL: return "SIGNAL";
        case LOG_WARN:   return "WARN";
        case LOG_ERROR:  return "ERROR";
        default:         return "INFO";
    }
}

static int logger_open_internal(MetroLogger *log, int sem_id, const char *role,
                                const char *path, int truncate, int echo_stdout) {
    if (log == NULL || role == NULL) {
        metro_error_msg("logger_open_internal: przekazano NULL.");
        return -1;
    }

    logger_reset(log);

    const char *target = (path != NULL && path[0] != '\0') ? path : METRO_LOG_FILE;
    if (truncate && ensure_parent_dir(target) == -1) {
        return -1;
    }

    int flags = truncate ? (O_WRONLY | O_CREAT | O_TRUNC)
                         : (O_WRONLY | O_APPEND);

    errno = 0;
    int fd = open(target, flags, METRO_IPC_PERMS);
    if (fd == -1) {
        metro_warn("open(log file)");
        return -1;
    }

    if (truncate) {
        errno = 0;
        if (fchmod(fd, METRO_IPC_PERMS) == -1) {
            metro_warn("fchmod(log file)");
            close(fd);
            return -1;
        }
    }

    log->fd = fd;
    log->sem_id = sem_id;
    log->echo_stdout = echo_stdout ? 1 : 0;
    log->use_color = 0;
    snprintf(log->role, sizeof(log->role), "%s", role);
    return 0;
}

void logger_reset(MetroLogger *log) {
    if (log == NULL) {
        return;
    }
    log->fd = -1;
    log->sem_id = -1;
    log->echo_stdout = 0;
    log->use_color = 0;
    log->role[0] = '\0';
}

int logger_init(MetroLogger *log, int sem_id, const char *role,
                const char *path, int echo_stdout) {
    return logger_open_internal(log, sem_id, role, path, 1, echo_stdout);
}

int logger_attach(MetroLogger *log, int sem_id, const char *role,
                  const char *path, int echo_stdout) {
    return logger_open_internal(log, sem_id, role, path, 0, echo_stdout);
}

void logger_close(MetroLogger *log) {
    if (log == NULL) {
        return;
    }
    if (log->fd != -1) {
        errno = 0;
        if (close(log->fd) == -1) {
            metro_warn("close(log file)");
        }
    }
    logger_reset(log);
}

int logger_log(MetroLogger *log, LogLevel level, const char *fmt, ...) {
    if (log == NULL || log->fd < 0 || fmt == NULL) {
        return -1;
    }

    char msg[512];
    va_list args;
    va_start(args, fmt);
    int msg_n = vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    if (msg_n < 0) {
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
    long ms = ts.tv_nsec / 1000000L;

    char plain[768];
    int n = snprintf(plain, sizeof(plain) - 1,
                     "[%02d:%02d:%02d.%03ld] [%-6s] [%-10s pid=%ld] %s",
                     tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, ms,
                     level_name(level), log->role, (long)getpid(), msg);
    if (n < 0) {
        return -1;
    }

    size_t body_len = ((size_t)n < sizeof(plain) - 1) ? (size_t)n : (sizeof(plain) - 2);
    plain[body_len] = '\n';
    size_t plain_len = body_len + 1;

    int locked = 0;
    if (log->sem_id >= 0) {
        if (ipc_sem_lock(log->sem_id, SEM_LOG_MUTEX) == 0) {
            locked = 1;
        } else if (errno == EIDRM || errno == EINVAL) {
            return -1;
        } else {
            metro_warn("semop(lock SEM_LOG_MUTEX)");
        }
    }

    int rc = 0;
    if (write_all(log->fd, plain, plain_len) == -1) {
        metro_warn("write(log file)");
        rc = -1;
    }

    if (log->echo_stdout) {
        if (write_all(STDOUT_FILENO, plain, plain_len) == -1 && errno != EPIPE) {
            metro_warn("write(stdout)");
        }
    }

    if (locked) {
        if (ipc_sem_unlock(log->sem_id, SEM_LOG_MUTEX) == -1 &&
            errno != EIDRM && errno != EINVAL) {
            metro_warn("semop(unlock SEM_LOG_MUTEX)");
        }
    }

    return rc;
}
