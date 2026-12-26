# Projekt SO: Stacja Metra (Temat 11) — szkic raportu PDF

## 1. Założenia i konfiguracja symulacji
- Architektura wieloprocesowa w C11 (`metro`, `zawiadowca`, `kasa`, `maszynista`, `pasazer`) + osobny podgląd `tools/monitor.cpp` (C++17, wyłącznie odczyt).
- Parametry CLI (`-n`, `-p`, `-r`, `-t`, `-m`, `-c`, `-b`, `-v`, `-f`, `-d`, `-x`, `-h`) i walidacja błędnych wartości z komunikatami na `stderr`.
- Obsługa duetu opiekun + dziecko `< 8` lat jako `seats_needed = 2` (2 miejsca, 2 osoby w bilansie).
- Zasada **spawned == delivered + rejected**.

## 2. Architektura i mechanizmy IPC
- Pamięć dzielona (`StationShm`) — konfiguracja, stan pociągów, kolejki peronowe, zajętość wejść `0..2`, liczniki bilansowe.
- Semafory System V (`SEM_SHM_MUTEX`, `SEM_STATION_CAPACITY`, `SEM_PLATFORM_READY`, `SEM_TRAIN_DEPART`) — wzajemne wykluczanie i limity współbieżności bez *busy waiting*.
- Kolejki komunikatów System V (`msg_ticket_id`, `msg_board_id`) — obsługa kasy oraz priorytetu VIP przy wsiadaniu (`MSG_BOARD_REQ_VIP`).
- Sygnały (`sigaction`, `sigsuspend`, `ITIMER_REAL`): `SIGUSR1` (wymuszony odjazd), `SIGUSR2` (zamknięcie stacji), `SIGINT`/`SIGTERM` (sprzątanie).
- Uprawnienia obiektów IPC: `0600`.
- Rejestrowanie zdarzeń do `logs/metro.log` i `logs/kasa_rejestr.log`.

## 3. Kluczowe algorytmy (opis + pseudokod)
- Cykl życia pasażera i wybór najkrótszego wejścia (`0`/`1` bagaż, `2` rower).
- Cykl pracy maszynisty (przejęcie peronu, limit `P`/`R`, kursy `A`/`B`, odjazd z timera lub `SIGUSR1`, domykanie po `SIGUSR2`).
- Zamykanie po rolach w `metro` (zakończenie generatora -> `SIGUSR2` -> wyjście wszystkich składów -> `SIGTERM` do `kasa` i `zawiadowca` -> usunięcie IPC).

## 4. Napotkane problemy i wprowadzone poprawki
1. **Wyścig startowy (`trains_active == 0`)** — wczesny pasażer mógł uznać stację za zamkniętą przed inkrementacją licznika przez maszynistę; rozwiązano przez ustawienie `trains_active = cfg.num_trains` w `main.c` przed uruchomieniem potomków.
2. **Wyścig przy zamykaniu (`SIGUSR2` / `-d`)** — wysyłka `BoardReqMsg` przeniesiona pod `SEM_SHM_MUTEX` z `IPC_NOWAIT`, a ostatni kończący się maszynista wywołuje `drain_queue_closed()`.
3. **Bilans dla duetu opiekun + dziecko (`seats_needed == 2`)** — poprawka naliczania `passengers_rejected += seats_needed` w `maszynista.c` (zamiast `++`).
4. **Timeouty T2 i T3 w `scripts/run_tests.sh`** — przy `violations=0` oba scenariusze trafiały w `SIGTERM` (`kod 124`) wyłącznie przez fizyczny czas przewozu (`T2`: `R=1`, 4442 próbki bez naruszeń w 90 s; `T3`: `P=1`, 2952 próbki bez naruszeń w 60 s). Limity podniesiono do `300 s` i `240 s`.

## 5. Elementy wyróżniające (pkt 5.3.d)
- `tools/monitor.cpp` — niezależny podgląd na żywo w C++17 (tryb read-only, paski `P`/`R`, kolory ANSI z automatycznym wyłączaniem poza TTY, `--once`, `--interval`).
- `tests/stress_monitor.c` — ciągły monitoring niezmienników w pamięci dzielonej co 20 ms podczas testów stresowych.
- `scripts/run_tests.sh` oraz `scripts/check_submission.sh` — pełna automatyzacja weryfikacji.

## 6. Wyniki testów (lokalnie + torus)

| Test | Konfiguracja | Wynik lokalny | Wynik `torus` | `peak_P` | `peak_R` | `peak_C` | `violations` |
|---|---|---|---|---|---|---|---|
| T1 | `-n 3 -p 6 -r 2 -t 3 -m 30 -c 10 -b 30 -v 100` | PASS | `<uzupełnić>` | `6/6` | `2/2` | `10/10` | `0` |
| T2 | `-n 4 -p 5 -r 1 -t 2 -m 120 -c 12 -b 40 -v 50` | PASS | `<uzupełnić>` | `5/5` | `1/1` | `12/12` | `0` |
| T3 | `-n 2 -p 1 -r 0 -t 2 -m 20 -c 6 -b 100` | PASS | `<uzupełnić>` | `1/1` | `0/0` | `6/6` | `0` |
| T4 | `-n 2 -p 10 -r 2 -t 15 -m 60 -c 10 -f 2 -d 6` | PASS | `<uzupełnić>` | `6/10` | `1/2` | `10/10` | `0` |
| T5 | Walidacja błędnych flag CLI | PASS | `<uzupełnić>` | — | — | — | — |
| T6 | Bez biletu, dzieci `< 8` bez opieki, dużo VIP | PASS | `<uzupełnić>` | `6/6` | `2/2` | `7/25` | `0` |

![img.png](img.png)

## 7. Indeks permalinków GitHub (pkt 5.2)

- **Procesy (`fork`, `execv`, `waitpid`):**
  - `fork()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/main.c#L152`, `src/pasazer.c#L243`
  - `execv()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/main.c#L161`, `src/pasazer.c#L250`
  - `waitpid()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/main.c#L263`, `src/pasazer.c#L117`
- **Sygnały i timery (`sigaction`, `sigsuspend`, `setitimer`, `kill`, `nanosleep`):**
  - `sigaction()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/signals.c#L32`, `src/signals.c#L54`
  - `sigsuspend()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/zawiadowca.c#L354`, `src/signals.c#L93`
  - `setitimer()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/zawiadowca.c#L49`
  - `kill()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/main.c#L82`
  - `nanosleep()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/maszynista.c#L89`, `src/pasazer.c#L200`
- **Semafory System V (`semget`, `semop`, `semctl`):**
  - `semget()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L131`
  - `semop()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L211`
  - `semctl()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L155`
- **Pamięć dzielona System V (`shmget`, `shmat`, `shmdt`, `shmctl`):**
  - `shmget()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L40`
  - `shmat()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L51`
  - `shmdt()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L97`
  - `shmctl()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L110` (normalne sprzątanie; ścieżka błędu: `L54`)
- **Kolejki komunikatów System V (`msgget`, `msgsnd`, `msgrcv`, `msgctl`):**
  - `msgget()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L249`
  - `msgsnd()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L298`
  - `msgrcv()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L312` (priorytet VIP opisany w `src/ticket.c#L54`)
  - `msgctl()`: `<REPO_URL>/blob/<COMMIT_HASH>/src/ipc.c#L287`


