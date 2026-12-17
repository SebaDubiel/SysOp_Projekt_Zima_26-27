#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "common.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void metro_fatal(const char *ctx) {
    int saved_errno = errno;
    const char *label = (ctx != NULL) ? ctx : "błąd krytyczny";

    if (saved_errno != 0) {
        errno = saved_errno;
        fprintf(stderr, "[FATAL] ");
        perror(label);
    } else {
        fprintf(stderr, "[FATAL] %s\n", label);
    }
    exit(EXIT_FAILURE);
}

void metro_warn(const char *ctx) {
    int saved_errno = errno;
    const char *label = (ctx != NULL) ? ctx : "ostrzeżenie";

    if (saved_errno != 0) {
        errno = saved_errno;
        fprintf(stderr, "[WARN] ");
        perror(label);
    } else {
        fprintf(stderr, "[WARN] %s\n", label);
    }
}

void metro_error_msg(const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "[BŁĄD] ");
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");
}

key_t metro_make_key(int proj_id) {
    errno = 0;
    key_t key = ftok(METRO_KEY_FILE, proj_id);
    if (key == (key_t)-1) {
        metro_fatal("ftok(METRO_KEY_FILE)");
    }
    return key;
}

void metro_config_defaults(SimConfig *cfg) {
    if (cfg == NULL) {
        return;
    }
    cfg->num_trains = 3;
    cfg->train_capacity_p = 12;
    cfg->bike_capacity_r = 3;
    cfg->depart_interval_sec = 5;
    cfg->trip_a_min_sec = 4;
    cfg->trip_a_max_sec = 7;
    cfg->trip_b_min_sec = 6;   /* Inny rozkład niż dla kierunku A */
    cfg->trip_b_max_sec = 10;
    cfg->total_passengers = 40;
    cfg->max_concurrent_proc = 25;
    cfg->spawn_min_ms = 150;
    cfg->spawn_max_ms = 600;
    cfg->bike_percent = 20;
    cfg->child_percent = 15;
    cfg->vip_permille = METRO_VIP_PERMILLE;
}

const char *metro_dir_str(MetroDirection dir) {
    return (dir == DIR_A) ? "A" : "B";
}
