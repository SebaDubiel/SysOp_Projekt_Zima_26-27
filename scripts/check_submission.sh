#!/usr/bin/env bash
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT_DIR" || exit 1

MONITOR_TMP="/tmp/metro_monitor_check_$$"
ERRORS=0
WARNINGS=0

cleanup() {
    rm -f "$MONITOR_TMP"
}
trap cleanup EXIT

ok()   { printf '[OK]   %s\n' "$1"; }
warn() { printf '[WARN] %s\n' "$1"; WARNINGS=$((WARNINGS + 1)); }
fail() { printf '[FAIL] %s\n' "$1"; ERRORS=$((ERRORS + 1)); }

echo "=== 1. Kompilacja projektu (make clean && make) ==="
if make clean && make; then
    ok "Kompilacja C11 zakonczona powodzeniem"
else
    fail "Blad kompilacji make"
fi

BINS=(bin/metro bin/zawiadowca bin/kasa bin/maszynista bin/pasazer)
for b in "${BINS[@]}"; do
    if [[ -x "$b" ]]; then
        ok "Obecny plik wykonywalny: $b"
    else
        fail "Brak lub brak praw +x: $b"
    fi
done

echo ""
echo "=== 2. Kompilacja dashboardu C++17 (tools/monitor.cpp) ==="
if [[ -f tools/monitor.cpp ]]; then
    if command -v g++ >/dev/null 2>&1; then
        if g++ -std=c++17 -D_XOPEN_SOURCE=700 -Wall -Wextra -pedantic -O2 \
               -Iinclude tools/monitor.cpp build/common.o build/ipc.o \
               -o "$MONITOR_TMP"; then
            ok "tools/monitor.cpp kompiluje sie bez bledow ($(g++ --version | head -n 1))"
        else
            fail "Blad kompilacji tools/monitor.cpp"
        fi
    else
        warn "Brak g++ w systemie — pomijam kompilacje tools/monitor.cpp"
    fi
else
    warn "Brak pliku tools/monitor.cpp"
fi

echo ""
echo "=== 3. Kontrola repozytorium Git ==="
if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    COMMIT_CNT="$(git rev-list --count HEAD 2>/dev/null || echo 0)"
    ok "Liczba commitow w repo: $COMMIT_CNT"
    echo "  Ostatnie 5 commitow:"
    git log -n 5 --oneline | sed 's/^/    /'
    STATUS_OUT="$(git status --short)"
    if [[ -z "$STATUS_OUT" ]]; then
        ok "Drzewo robocze Git jest czyste"
    else
        warn "Niezatwierdzone zmiany w repozytorium:"
        printf '%s\n' "$STATUS_OUT" | sed 's/^/    /'
    fi
else
    warn "Katalog nie jest repozytorium Git"
fi

echo ""
echo "=== 4. Szybki audyt statyczny src/ i include/ ==="
PERMS_HITS="$(grep -rnE '\b0(666|777)\b' src include 2>/dev/null || true)"
if [[ -n "$PERMS_HITS" ]]; then
    printf '%s\n' "$PERMS_HITS" | sed 's/^/    /'
    warn "Wykryto potencjalnie zbyt szerokie prawa (0666/0777) — zweryfikuj 0600"
else
    ok "Brak 0666/0777 w src/ i include/"
fi

EXEC_HITS="$(grep -rnE '\b(system|popen)\s*\(' src include 2>/dev/null || true)"
if [[ -n "$EXEC_HITS" ]]; then
    printf '%s\n' "$EXEC_HITS" | sed 's/^/    /'
    warn "Wykryto wywolanie system()/popen() — zweryfikuj"
else
    ok "Brak system()/popen()"
fi

SIG_HITS="$(grep -rnE '^[^/*]*\bsignal\s*\(' src 2>/dev/null || true)"
if [[ -n "$SIG_HITS" ]]; then
    printf '%s\n' "$SIG_HITS" | sed 's/^/    /'
    warn "Wykryto wywolanie signal() — preferowane jest sigaction()"
else
    ok "Brak wywolan signal() w kodzie src/"
fi

ERR_HITS="$(grep -rnE '\b(perror|strerror|errno|metro_warn)\b' src 2>/dev/null | wc -l | tr -d ' ')"
if [[ "${ERR_HITS:-0}" -gt 0 ]]; then
    ok "Obsluga bledow (perror/strerror/errno/metro_warn): $ERR_HITS wystapien w src/"
else
    warn "Nie wykryto obslugi bledow w src/"
fi

echo ""
echo "=== 5. Zasoby IPC uzytkownika $USER ==="
if command -v ipcs >/dev/null 2>&1; then
    IPC_LINES="$(ipcs -q -m -s 2>/dev/null | awk -v u="$USER" '$3 == u { print }')"
    if [[ -z "$IPC_LINES" ]]; then
        ok "Brak pozostawionych zasobow IPC dla uzytkownika $USER"
    else
        warn "Wykryto aktywne zasoby IPC dla $USER (sprawdz czy nie trwa test):"
        printf '%s\n' "$IPC_LINES" | sed 's/^/    /'
    fi
else
    warn "Brak polecenia ipcs"
fi

echo ""
echo "=== 6. Indeks wywolan systemowych pod permalinki GitHub ==="
for sym in fork execv waitpid sigaction sigsuspend setitimer kill \
           semget semop semctl shmget shmat shmdt shmctl \
           msgget msgsnd msgrcv msgctl nanosleep; do
    HIT="$(grep -rnE "\b${sym}\s*\(" src 2>/dev/null | head -n 2 | tr '\n' ' ' || true)"
    if [[ -n "$HIT" ]]; then
        printf '  %-12s -> %s\n' "$sym" "$HIT"
    fi
done

echo ""
echo "========================================"
printf 'Wynik check_submission: %d bledow, %d ostrzezen\n' "$ERRORS" "$WARNINGS"
echo "========================================"
[[ "$ERRORS" -eq 0 ]]
