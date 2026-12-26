#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

extern "C" {
#include "common.h"
#include "ipc.h"
#include "metro.h"
}

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace {

volatile sig_atomic_t g_stop = 0;

void handle_stop(int) {
    g_stop = 1;
}

struct Options {
    int interval_ms = 200;
    int wait_ms = 5000;
    bool once = false;
    bool use_color = true;
};

struct ColorPalette {
    const char *reset = "";
    const char *bold = "";
    const char *dim = "";
    const char *green = "";
    const char *yellow = "";
    const char *red = "";
    const char *cyan = "";
    const char *magenta = "";

    explicit ColorPalette(bool enabled) {
        if (enabled) {
            reset = "\033[0m";
            bold = "\033[1m";
            dim = "\033[2m";
            green = "\033[32m";
            yellow = "\033[33m";
            red = "\033[31m";
            cyan = "\033[36m";
            magenta = "\033[35m";
        }
    }
};

void sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec req{};
    struct timespec rem{};
    req.tv_sec = ms / 1000;
    req.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) == -1) {
        if (errno == EINTR && !g_stop) {
            req = rem;
            continue;
        }
        break;
    }
}

bool parse_int_arg(const char *s, int min_v, int max_v, int &out) {
    if (s == nullptr || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < min_v || v > max_v) {
        return false;
    }
    out = static_cast<int>(v);
    return true;
}

void print_usage(const char *prog) {
    std::cout << "Użycie: " << (prog ? prog : "monitor") << " [opcje]\n"
              << "  --interval <50..5000>  odświeżanie w ms (domyślnie 200)\n"
              << "  --wait <0..30000>      czas oczekiwania na start IPC w ms (domyślnie 5000)\n"
              << "  --once                 pojedynczy zrzut stanu i wyjście\n"
              << "  --no-color             wyłącz kolory ANSI\n"
              << "  -h, --help             pokaż tę pomoc\n";
}

// Zwraca: 0 = OK, 1 = pomoc, -1 = błąd
int parse_args(int argc, char *argv[], Options &opts) {
    opts.use_color = (isatty(STDOUT_FILENO) == 1);
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 1;
        }
        if (arg == "--once") {
            opts.once = true;
        } else if (arg == "--no-color") {
            opts.use_color = false;
        } else if (arg == "--interval") {
            if (i + 1 >= argc || !parse_int_arg(argv[++i], 50, 5000, opts.interval_ms)) {
                std::cerr << "Błąd: --interval wymaga liczby z zakresu [50..5000].\n";
                return -1;
            }
        } else if (arg == "--wait") {
            if (i + 1 >= argc || !parse_int_arg(argv[++i], 0, 30000, opts.wait_ms)) {
                std::cerr << "Błąd: --wait wymaga liczby z zakresu [0..30000].\n";
                return -1;
            }
        } else {
            std::cerr << "Błąd: nieznana opcja '" << arg << "'. Użyj --help.\n";
            return -1;
        }
    }
    return 0;
}

const char *train_state_str(MetroTrainState st) {
    switch (st) {
        case TRAIN_WAITING:    return "OCZEKUJE";
        case TRAIN_BOARDING:   return "WSIADANIE";
        case TRAIN_IN_TRANSIT: return "W TRASIE";
        case TRAIN_FINISHED:   return "KONIEC";
        default:               return "NIEZNANY";
    }
}

const char *train_state_color(MetroTrainState st, const ColorPalette &c) {
    switch (st) {
        case TRAIN_WAITING:    return c.dim;
        case TRAIN_BOARDING:   return c.green;
        case TRAIN_IN_TRANSIT: return c.cyan;
        case TRAIN_FINISHED:   return c.red;
        default:               return c.reset;
    }
}

std::string render_bar(int value, int capacity, int width) {
    if (capacity <= 0) {
        return "[" + std::string(static_cast<std::size_t>(width), '-') + "]";
    }
    int clamped = value;
    if (clamped < 0) clamped = 0;
    if (clamped > capacity) clamped = capacity;
    int filled = (clamped * width) / capacity;
    return "[" + std::string(static_cast<std::size_t>(filled), '#') +
           std::string(static_cast<std::size_t>(width - filled), '.') + "]";
}

bool read_snapshot(const MetroIpc &ipc, StationShm &out, bool &ipc_removed) {
    ipc_removed = false;
    if (ipc_sem_lock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        if (errno == EIDRM || errno == EINVAL) {
            ipc_removed = true;
        }
        return false;
    }
    std::memcpy(&out, ipc.shm, sizeof(StationShm));
    if (ipc_sem_unlock(ipc.sem_id, SEM_SHM_MUTEX) == -1) {
        if (errno == EIDRM || errno == EINVAL) {
            ipc_removed = true;
        }
        return false;
    }
    return true;
}

void render_dashboard(const StationShm &s, const Options &opts,
                      const ColorPalette &c, bool first_frame) {
    std::ostringstream out;
    if (!opts.once) {
        if (first_frame) {
            out << "\033[2J";
        }
        out << "\033[H";
    }

    const char *st_label = s.station_open ? "OTWARTA" : "ZAMKNIĘTA";
    const char *st_color = s.station_open ? c.green : c.red;

    out << c.bold << "=== METRO (Temat 11) — Live Monitor ===" << c.reset << "\n";
    out << "Stacja: " << st_color << c.bold << st_label << c.reset
        << " | Symulacja: " << (s.simulation_running ? "AKTYWNA" : "ZAKOŃCZONA")
        << " | metro PID=" << s.pid_metro
        << " | zawiadowca PID=" << s.pid_zawiadowca << "\n";
    out << "Konfiguracja: N=" << s.cfg.num_trains
        << " P=" << s.cfg.train_capacity_p
        << " R=" << s.cfg.bike_capacity_r
        << " T=" << s.cfg.depart_interval_sec << "s"
        << " C=" << s.cfg.max_concurrent_proc
        << " VIP=" << s.cfg.vip_permille << " prom.\n\n";

    // Peron i aktywny skład
    out << c.bold << "[PERON]" << c.reset << "\n";
    if (s.current_train_idx >= 0 && s.current_train_idx < METRO_MAX_TRAINS) {
        out << "  Skład przy peronie: #" << s.current_train_idx
            << " -> kier. " << c.cyan << metro_dir_str(s.current_dir) << c.reset
            << (s.force_depart ? " (SIGUSR1)" : "") << "\n";
        out << "  Pasażerowie: " << render_bar(s.passengers_on_board, s.cfg.train_capacity_p, 20)
            << " " << s.passengers_on_board << "/" << s.cfg.train_capacity_p << "\n";
        out << "  Rowery:      " << render_bar(s.bikes_on_board, s.cfg.bike_capacity_r, 20)
            << " " << s.bikes_on_board << "/" << s.cfg.bike_capacity_r << "\n";
    } else {
        out << "  " << c.dim << "Brak składu przy peronie." << c.reset << "\n";
    }

    out << "  Oczekujący A: " << s.waiting_platform_a
        << " (rowery: " << s.waiting_bikes_a << ")"
        << " | Oczekujący B: " << s.waiting_platform_b
        << " (rowery: " << s.waiting_bikes_b << ")"
        << " | VIP w kolejce: " << c.magenta << s.vip_waiting_train << c.reset << "\n\n";

    // Wejścia (0, 1: bagaż, 2: rowery)
    out << c.bold << "[WEJŚCIA]" << c.reset << "\n";
    for (int i = 0; i < METRO_NUM_ENTRANCES; ++i) {
        const char *kind = (i == 2) ? "rowery" : "bagaż ";
        bool busy = (s.entrances_busy[i] > 0);
        out << "  Wejście " << i << " (" << kind << "): "
            << (busy ? c.yellow : c.green)
            << (busy ? "ZAJĘTE" : "WOLNE ") << c.reset
            << " | kolejka=" << s.entrance_queue[i] << "\n";
    }
    out << "\n";

    // Flota pociągów
    out << c.bold << "[FLOTA POCIĄGÓW]" << c.reset
        << " (aktywne=" << s.trains_active << "/" << s.cfg.num_trains << ")\n";
    out << "  ID   PID        STAN       KIER  KURSY  PAS/P    ROW/R\n";
    int n_trains = s.cfg.num_trains;
    if (n_trains > METRO_MAX_TRAINS) n_trains = METRO_MAX_TRAINS;
    int total_trips = 0;
    for (int i = 0; i < n_trains; ++i) {
        const auto &t = s.trains[i];
        total_trips += t.trips_completed;
        std::ostringstream pp, rr;
        pp << t.passengers << "/" << s.cfg.train_capacity_p;
        rr << t.bikes << "/" << s.cfg.bike_capacity_r;
        out << "  #" << std::left << std::setw(4) << i
            << std::setw(11) << t.pid
            << train_state_color(t.state, c) << std::setw(11) << train_state_str(t.state) << c.reset
            << std::setw(6) << metro_dir_str(t.direction)
            << std::setw(7) << t.trips_completed
            << std::setw(9) << pp.str()
            << rr.str() << "\n";
    }
    out << "\n";

    // Bilans osób
    int unaccounted = s.passengers_spawned - (s.passengers_delivered + s.passengers_rejected);
    out << c.bold << "[BILANS OSÓB]" << c.reset << "\n";
    out << "  Wygenerowano: " << s.passengers_spawned
        << " | Wsiadło: " << s.passengers_boarded
        << " | Dowieziono: " << c.green << s.passengers_delivered << c.reset
        << " | Odrzucono: " << c.yellow << s.passengers_rejected << c.reset << "\n";
    out << "  Aktywne procesy: " << s.active_passengers << "/" << s.cfg.max_concurrent_proc
        << " | Łącznie kursów: " << total_trips
        << " | W toku/kolejce: " << unaccounted << "\n";

    if (!opts.once) {
        out << "\n" << c.dim << "Ctrl+C kończy podgląd (symulacja działa dalej)." << c.reset << "\n"
            << "\033[J";
    }

    std::cout << out.str() << std::flush;
}

} // namespace

int main(int argc, char *argv[]) {
    Options opts;
    int parse_rc = parse_args(argc, argv, opts);
    if (parse_rc == 1) {
        return EXIT_SUCCESS;
    }
    if (parse_rc < 0) {
        return EXIT_FAILURE;
    }

    struct sigaction sa{};
    sa.sa_handler = handle_stop;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, nullptr) == -1 ||
        sigaction(SIGTERM, &sa, nullptr) == -1) {
        std::perror("sigaction");
        return EXIT_FAILURE;
    }

    MetroIpc ipc{};
    bool attached = false;
    int waited = 0;
    while (!g_stop && waited <= opts.wait_ms) {
        if (ipc_attach_all(&ipc) == 0) {
            attached = true;
            break;
        }
        if (waited >= opts.wait_ms) {
            break;
        }
        sleep_ms(100);
        waited += 100;
    }
    if (!attached) {
        std::cerr << "Nie udało się podłączyć do IPC stacji (uruchom najpierw ./bin/metro).\n";
        return EXIT_FAILURE;
    }

    ColorPalette palette(opts.use_color);
    StationShm snap{};
    bool first_frame = true;

    while (!g_stop) {
        bool ipc_removed = false;
        if (!read_snapshot(ipc, snap, ipc_removed)) {
            if (ipc_removed) {
                std::cout << "\nSymulacja zakończona — zasoby IPC zostały usunięte.\n";
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        render_dashboard(snap, opts, palette, first_frame);
        first_frame = false;

        if (opts.once || !snap.simulation_running) {
            break;
        }
        sleep_ms(opts.interval_ms);
    }

    ipc_detach_all(&ipc);
    return EXIT_SUCCESS;
}
