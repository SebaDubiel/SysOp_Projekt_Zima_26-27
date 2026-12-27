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
1. **Wyścig startowy (`trains_active == 0`)** — wczesny pasażer mógł uznać stację za zamkniętą przed inkrementacją licznika przez maszynistę; rozwiązano przez ustawienie `trains_active = cfg.num_trains` w `src/main.c` przed uruchomieniem potomków.
2. **Wyścig przy zamykaniu (`SIGUSR2` / `-d`)** — wysyłka `BoardReqMsg` przeniesiona pod `SEM_SHM_MUTEX` z `IPC_NOWAIT`, a ostatni kończący się maszynista wywołuje `drain_queue_closed()`.
3. **Bilans dla duetu opiekun + dziecko (`seats_needed == 2`)** — poprawka naliczania `passengers_rejected += seats_needed` w `src/maszynista.c` (zamiast `++`).
4. **Timeouty T2 i T3 w `scripts/run_tests.sh`** — przy `violations=0` oba scenariusze trafiały w `SIGTERM` (`kod 124`) wyłącznie przez fizyczny czas przewozu (`T2`: `R=1`, 4442 próbki bez naruszeń w 90 s; `T3`: `P=1`, 2952 próbki bez naruszeń w 60 s). Limity podniesiono do `300 s` i `240 s`.
5. **Opóźnienie ostatniej próbki monitora (obserwacja testowa T6 na `torusie`)** — w końcówce logu monitor wypisał `trips=7` i `deliv=29` przy `board=30` i `8` zarejestrowanych odjazdach, ponieważ ostatni kurs składu `#1` (`dostarczono=1`, czas `21:11:57.935`) zakończył się tuż po ostatnim odczycie próbki; po jego doliczeniu bilans wynosi `29 + 1 = 30 == board`.

## 5. Elementy wyróżniające (pkt 5.3.d)
- `tools/monitor.cpp` — niezależny podgląd na żywo w C++17 (tryb read-only, paski `P`/`R`, kolory ANSI z automatycznym wyłączaniem poza TTY, `--once`, `--interval`).
- `tests/stress_monitor.c` — ciągły monitoring niezmienników w pamięci dzielonej co 20 ms podczas testów stresowych.
- `scripts/run_tests.sh` oraz `scripts/check_submission.sh` — pełna automatyzacja weryfikacji.

## 6. Wyniki testów (lokalnie + `torus.uck.pk.edu.pl`)

Środowisko uczelniane (`torus`): `ulimit -u = 5010`, `./scripts/check_submission.sh` -> **0 błędów, 0 ostrzeżeń**, `./scripts/run_tests.sh` -> **6 PASS, 0 FAIL**. Po zakończeniu wszystkich testów `ipcs | grep "$USER"` był pusty, a `ps -u "$USER"` nie wykazał procesów potomnych ani zombie.

| Test | Konfiguracja | Cel weryfikacji | Wynik lok. / `torus` | `peak_P` | `peak_R` | `peak_C` | `violations` |
|---|---|---|---|---|---|---|---|
| T1 | `-n 3 -p 6 -r 2 -t 3 -m 30 -c 10 -b 30 -v 100` | Pełna symulacja bazowa (VIP, rowery, bilans osób) | PASS / PASS | `6/6` | `2/2` | `10/10` | `0` |
| T2 | `-n 4 -p 5 -r 1 -t 2 -m 120 -c 12 -b 40 -v 50` | Wąskie gardło rowerowe (`R=1`) i brak zakleszczeń | PASS / PASS | `5/5` | `1/1` | `12/12` | `0` |
| T3 | `-n 2 -p 1 -r 0 -t 2 -m 20 -c 6 -b 100` | Skrajna pojemność składu (`P=1`, `R=0`) | PASS / PASS | `1/1` | `0/0` | `6/6` | `0` |
| T4 | `-n 2 -p 10 -r 2 -t 15 -m 60 -c 10 -f 2 -d 6` | Sygnały `SIGUSR1` (odjazd niepełny) i `SIGUSR2` (zamknięcie) | PASS / PASS | `6/10` | `1/2` | `10/10` | `0` |
| T5 | Niepoprawne flagi CLI | Walidacja danych wejściowych i komunikaty na `stderr` | PASS / PASS | — | — | — | — |
| T6 | Bez biletu, dzieci `< 8` bez opieki, dużo VIP | Odmowy wejścia, duety (`seats_needed=2`), priorytet VIP i zamykanie po `SIGUSR2` | PASS / PASS | `6/6` | `2/2` | `7/25` (lok.) / `9/25` (`torus`) | `0` |

**Weryfikacja bilansu T6 na `torusie` (`samples=1316`, `violations=0`):** generator uruchomił 40 procesów / 45 osób (5 duetów opiekun + dziecko `< 8`). Kasa obsłużyła 35 żądań (`std=20`, `vip=5`, `odmowa_dziecko=10`, `odmowa_zamkn=0`, `odmowa_dane=0`). 5 osób bez biletu + 10 odmów dzieciom = `rej=15`, a 25 wydanych biletów (w tym 5 duetów) = `board=30` (`30 + 15 = 45 = spawn`). Po wysłaniu `SIGUSR2` przez zawiadowcę (`21:11:51.935`) składy `#2`, `#0` i `#1` zakończyły pracę przed zamknięciem zawiadowcy i kasy (`sygnal=15`, `21:11:57.937`).

![Rys. 1. Interaktywny podgląd stanu stacji (`tools/monitor` w C++17)](img.png)

## 7. Indeks permalinków GitHub (pkt 5.2)

Wszystkie odnośniki wskazują na zatwierdzony stan repozytorium (`cef0a6c`): `https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/`.

- **a) Tworzenie i obsługa plików (`open`, `write`, `close`):**
  - `open()` — log główny (z uprawnieniami `METRO_IPC_PERMS`): [src/logger.c#L100](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/logger.c#L100); rejestr kasy (`O_WRONLY | O_CREAT | O_TRUNC`, `METRO_IPC_PERMS`): [src/ticket.c#L224](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L224).
  - `write()` — pętle pełnego zapisu bufora: [src/logger.c#L46](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/logger.c#L46), [src/ticket.c#L192](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L192).
  - `close()` — zamykanie deskryptorów logu i rejestru (również na ścieżkach błędów): [src/logger.c#L110](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/logger.c#L110), [src/logger.c#L150](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/logger.c#L150), [src/ticket.c#L233](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L233), [src/ticket.c#L242](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L242), [src/ticket.c#L304](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L304).
  - *(Uwaga: zamiast `creat()` użyto `open(..., O_CREAT | ...)`; `read()` i `unlink()` nie są używane — pliki logów są tworzone w trybie zapisu i zachowywane po symulacji jako artefakt analizy.)*
- **b) Tworzenie i obsługa procesów (`fork`, `execv`, `waitpid`, `exit`, `_exit`):**
  - `fork()`: [src/main.c#L152](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/main.c#L152), [src/pasazer.c#L243](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/pasazer.c#L243)
  - `execv()`: [src/main.c#L161](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/main.c#L161), [src/pasazer.c#L250](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/pasazer.c#L250)
  - `waitpid()`: [src/main.c#L263](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/main.c#L263), [src/pasazer.c#L117](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/pasazer.c#L117)
  - `_exit()` (wyjście potomka po nieudanym `execv()` bez opróżniania buforów rodzica): [src/main.c#L163](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/main.c#L163), [src/pasazer.c#L252](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/pasazer.c#L252)
  - `exit()` (zakończenie przy błędzie krytycznym w `metro_fatal()`): [src/common.c#L24](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L24)
- **c) Wątki (`pthread_*`):** celowo nieużywane — architektura w pełni wieloprocesowa.
- **d) Sygnały i timery (`sigaction`, `sigsuspend`, `setitimer`, `kill`, `nanosleep`):**
  - `sigaction()` *(świadomie zamiast przestarzałego `signal()`; `raise()` nieużywane)*: [src/signals.c#L32](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/signals.c#L32), [src/signals.c#L54](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/signals.c#L54)
  - `sigsuspend()`: [src/zawiadowca.c#L354](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/zawiadowca.c#L354), [src/signals.c#L93](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/signals.c#L93)
  - `setitimer()`: [src/zawiadowca.c#L49](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/zawiadowca.c#L49)
  - `kill()`: [src/main.c#L82](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/main.c#L82)
  - `nanosleep()`: [src/maszynista.c#L89](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/maszynista.c#L89), [src/pasazer.c#L200](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/pasazer.c#L200)
- **e) Synchronizacja procesów — semafory System V (`ftok`, `semget`, `semop`, `semctl`):**
  - `ftok()` (wspólna funkcja pomocnicza dla semaforów, pamięci dzielonej i kolejek): [src/common.c#L51](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L51) (obsługa błędu: [L53](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L53))
  - `semget()`: [src/ipc.c#L131](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L131)
  - `semop()`: [src/ipc.c#L211](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L211)
  - `semctl()`: [src/ipc.c#L155](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L155)
- **f) Łącza nazwane i nienazwane (`mkfifo`, `pipe`, `dup`, `dup2`, `popen`):** celowo nieużywane — komunikację realizują kolejki komunikatów i pamięć dzielona System V.
- **g) Segmenty pamięci dzielonej System V (`ftok`, `shmget`, `shmat`, `shmdt`, `shmctl`):**
  - `ftok()`: [src/common.c#L51](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L51)
  - `shmget()`: [src/ipc.c#L40](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L40)
  - `shmat()`: [src/ipc.c#L51](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L51)
  - `shmdt()`: [src/ipc.c#L97](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L97)
  - `shmctl()` (normalne sprzątanie / ścieżka błędu): [src/ipc.c#L110](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L110), [src/ipc.c#L54](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L54)
- **h) Kolejki komunikatów System V (`ftok`, `msgget`, `msgsnd`, `msgrcv`, `msgctl`):**
  - `ftok()`: [src/common.c#L51](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L51)
  - `msgget()`: [src/ipc.c#L249](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L249)
  - `msgsnd()`: [src/ipc.c#L298](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L298)
  - `msgrcv()` (priorytet VIP opisany w [src/ticket.c#L54](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L54)): [src/ipc.c#L312](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L312)
  - `msgctl()`: [src/ipc.c#L287](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ipc.c#L287)
- **i) Gniazda (`socket`, `bind`, `listen`, `accept`, `connect`):** celowo nieużywane — symulacja działa lokalnie na jednej maszynie.
- **Obsługa błędów (`perror`, `stderr`, własne funkcje zgłaszania — pkt 4.1.c i 5.3.c):**
  - `metro_fatal()` (`fprintf(stderr, ...)`, `perror()`, `exit(EXIT_FAILURE)`): [src/common.c#L18](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L18)–[L24](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L24)
  - `metro_warn()` (`fprintf(stderr, ...)`, `perror()`): [src/common.c#L32](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L32)–[L36](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L36)
  - Wypisywanie błędów walidacji `[BŁĄD]` na `stderr`: [src/common.c#L42](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L42)–[L46](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/common.c#L46)
  - Przykłady użycia `metro_warn()` przy operacjach plikowych: [src/logger.c#L102](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/logger.c#L102), [src/logger.c#L151](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/logger.c#L151), [src/ticket.c#L226](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L226), [src/ticket.c#L292](https://github.com/SebaDubiel/SysOp_Projekt_Zima_26-27/blob/cef0a6c/src/ticket.c#L292).



