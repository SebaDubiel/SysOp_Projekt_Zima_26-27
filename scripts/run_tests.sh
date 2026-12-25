#!/usr/bin/env bash
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT_DIR" || exit 1

MONITOR_BIN="/tmp/metro_stress_monitor_$$"
MONITOR_PID=""
FAILED=0
PASSED=0

cleanup() {
    if [[ -n "$MONITOR_PID" ]] && kill -0 "$MONITOR_PID" 2>/dev/null; then
        kill -TERM "$MONITOR_PID" 2>/dev/null || true
        wait "$MONITOR_PID" 2>/dev/null || true
    fi
    rm -f "$MONITOR_BIN"
}
trap cleanup EXIT

ipc_count() {
    ipcs -q -m -s 2>/dev/null | awk -v u="$USER" '$3 == u { c++ } END { print c + 0 }'
}

record_result() {
    local ok="$1"
    local name="$2"
    if [[ "$ok" -eq 1 ]]; then
        printf '[PASS] %s\n' "$name"
        PASSED=$((PASSED + 1))
    else
        printf '[FAIL] %s\n' "$name"
        FAILED=$((FAILED + 1))
    fi
}

check_log_invariants() {
    local max_p="$1"
    local max_r="$2"
    local log_file="logs/metro.log"

    if [[ ! -f "$log_file" ]]; then
        echo "  Brak pliku $log_file"
        return 1
    fi
    if grep -q "BLAD NIEZMIENNIKA" "$log_file"; then
        echo "  Wykryto BLAD NIEZMIENNIKA w logu!"
        return 1
    fi
    if grep -q "Nieoczekiwane zakonczenie" "$log_file"; then
        echo "  Wykryto Nieoczekiwane zakonczenie w logu!"
        return 1
    fi

    awk -v mp="$max_p" -v mr="$max_r" '
        /odjezdza w kierunku/ {
            if (match($0, /pasazerowie=[0-9]+\/[0-9]+/)) {
                s = substr($0, RSTART + 12, RLENGTH - 12)
                split(s, a, "/")
                if (a[1] + 0 > a[2] + 0 || a[1] + 0 > mp) {
                    print "  Przekroczenie P:", $0
                    bad = 1
                }
            }
            if (match($0, /rowery=[0-9]+\/[0-9]+/)) {
                s = substr($0, RSTART + 7, RLENGTH - 7)
                split(s, b, "/")
                if (b[1] + 0 > b[2] + 0 || b[1] + 0 > mr) {
                    print "  Przekroczenie R:", $0
                    bad = 1
                }
            }
            deps++
        }
        END {
            printf "  Liczba zarejestrowanych odjazdow: %d\n", deps + 0
            exit (bad ? 1 : 0)
        }
    ' "$log_file"
}

run_auto_scenario() {
    local name="$1"
    local limit_sec="$2"
    local max_p="$3"
    local max_r="$4"
    shift 4

    printf '\n=== %s ===\n' "$name"
    local ipc_before
    ipc_before="$(ipc_count)"
    mkdir -p logs
    rm -f logs/metro.log

    local mon_log="/tmp/metro_mon_$$.log"
    rm -f "$mon_log"

    timeout "$limit_sec" ./bin/metro "$@" &
    local metro_pid=$!

    sleep 0.4
    "$MONITOR_BIN" >"$mon_log" 2>&1 &
    MONITOR_PID=$!

    wait "$metro_pid"
    local m_rc=$?

    wait "$MONITOR_PID"
    local mon_rc=$?
    MONITOR_PID=""

    local ipc_after
    ipc_after="$(ipc_count)"

    cat "$mon_log"
    rm -f "$mon_log"

    local ok=1
    if [[ "$m_rc" -ne 0 ]]; then
        echo "  metro zakonczylo sie kodem $m_rc (124 = timeout/zakleszczenie)"
        ok=0
    fi
    if [[ "$mon_rc" -ne 0 ]]; then
        echo "  stress_monitor zglosil blad/naruszenie (rc=$mon_rc)"
        ok=0
    fi
    if ! check_log_invariants "$max_p" "$max_r"; then
        ok=0
    fi
    if [[ "$ipc_after" -ne "$ipc_before" ]]; then
        echo "  Wyciek IPC: przed=$ipc_before po=$ipc_after"
        ok=0
    fi

    echo "  Ostatnie linie logs/metro.log:"
    tail -n 10 logs/metro.log 2>/dev/null | sed 's/^/    /'
    record_result "$ok" "$name"
}

run_external_pasazer_scenario() {
    local name="$1"
    printf '\n=== %s ===\n' "$name"
    local ipc_before
    ipc_before="$(ipc_count)"
    mkdir -p logs
    rm -f logs/metro.log

    local mon_log="/tmp/metro_mon_$$.log"
    rm -f "$mon_log"

    timeout 60 ./bin/metro -n 3 -p 6 -r 2 -t 2 -x &
    local metro_pid=$!

    sleep 0.5
    "$MONITOR_BIN" >"$mon_log" 2>&1 &
    MONITOR_PID=$!

    timeout 40 ./bin/pasazer -m 40 -e 25 -u 25 -v 200
    local p_rc=$?

    local zaw_pid
    zaw_pid="$(sed -n 's/.*zawiadowca pid=\([0-9][0-9]*\).*/\1/p' logs/metro.log | tail -n 1)"
    if [[ -n "$zaw_pid" ]]; then
        kill -USR2 "$zaw_pid" 2>/dev/null || true
    fi

    wait "$metro_pid"
    local m_rc=$?

    wait "$MONITOR_PID"
    local mon_rc=$?
    MONITOR_PID=""

    local ipc_after
    ipc_after="$(ipc_count)"

    cat "$mon_log"
    rm -f "$mon_log"

    local ok=1
    if [[ "$p_rc" -ne 0 || "$m_rc" -ne 0 || "$mon_rc" -ne 0 ]]; then
        echo "  Kody: pasazer=$p_rc metro=$m_rc monitor=$mon_rc"
        ok=0
    fi
    if ! check_log_invariants 6 2; then
        ok=0
    fi
    if [[ "$ipc_after" -ne "$ipc_before" ]]; then
        echo "  Wyciek IPC: przed=$ipc_before po=$ipc_after"
        ok=0
    fi

    echo "  Ostatnie linie logs/metro.log:"
    tail -n 10 logs/metro.log 2>/dev/null | sed 's/^/    /'
    record_result "$ok" "$name"
}

run_cli_validation_test() {
    local name="T5: Walidacja blednych argumentow CLI (4.1.b)"
    printf '\n=== %s ===\n' "$name"
    local ipc_before
    ipc_before="$(ipc_count)"
    local ok=1
    local err_file="/tmp/metro_cli_err_$$.txt"

    local cases=(
        "-n 0"
        "-p -1"
        "-p 5 -r 10"
        "-m abc"
        "-v 1001"
        "-z"
    )
    for args in "${cases[@]}"; do
        # shellcheck disable=SC2086
        ./bin/metro $args >/dev/null 2>"$err_file"
        local rc=$?
        if [[ "$rc" -eq 0 || ! -s "$err_file" ]]; then
            echo "  Brak odrzucenia/komunikatu dla: ./bin/metro $args (rc=$rc)"
            ok=0
        else
            printf '  OK (%s): %s\n' "$args" "$(head -n 1 "$err_file")"
        fi
    done
    rm -f "$err_file"

    local ipc_after
    ipc_after="$(ipc_count)"
    if [[ "$ipc_after" -ne "$ipc_before" ]]; then
        echo "  Wyciek IPC po blednych argumentach: przed=$ipc_before po=$ipc_after"
        ok=0
    fi
    record_result "$ok" "$name"
}

if [[ ! -x ./bin/metro || ! -x ./bin/pasazer ]]; then
    echo "Brak ./bin/metro lub ./bin/pasazer — uruchom najpierw make." >&2
    exit 1
fi

echo "Kompilacja stress_monitor..."
gcc -std=c11 -D_XOPEN_SOURCE=700 -Wall -Wextra -pedantic -g -Iinclude \
    tests/stress_monitor.c build/common.o build/ipc.o -o "$MONITOR_BIN" || exit 1

run_auto_scenario "T1: Pelna symulacja end-to-end" 60 6 2 \
    -n 3 -p 6 -r 2 -t 3 -m 30 -c 10 -b 30 -v 100

run_auto_scenario "T2: Test stresowy i limit wspolbieznosci C" 300 5 1 \
    -n 4 -p 5 -r 1 -t 2 -m 120 -c 12 -b 40 -v 50

run_auto_scenario "T3: Pojemnosci brzegowe (P=1, R=0)" 240 1 0 \
    -n 2 -p 1 -r 0 -t 2 -m 20 -c 6 -b 100

run_auto_scenario "T4: Automatyczne sygnaly SIGUSR1 (-f) i SIGUSR2 (-d)" 60 10 2 \
    -n 2 -p 10 -r 2 -t 15 -m 60 -c 10 -f 2 -d 6

run_cli_validation_test

run_external_pasazer_scenario "T6: Bez biletu, dzieci <8 bez opieki i duzo VIP"

printf '\n========================================\n'
printf 'Podsumowanie: %d PASS, %d FAIL\n' "$PASSED" "$FAILED"
printf '========================================\n'
[[ "$FAILED" -eq 0 ]]
