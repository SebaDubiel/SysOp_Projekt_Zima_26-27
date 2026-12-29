# Projekt SO – Temat 11: Metro

Wieloprocesowa symulacja stacji metra w języku C11 (POSIX / System V IPC) z niezależnym panelem podglądu na żywo w C++17, przeznaczona do uruchomienia na serwerze `torus`.

## Architektura procesów
- `bin/metro` – proces nadrzędny inicjalizujący zasoby IPC (prawa `0600`), walidujący argumenty CLI, uruchamiający procesy potomne (`fork()` + `execv()`) oraz koordynujący zamykanie po rolach i sprzątanie IPC.
- `bin/zawiadowca` – odmierzanie interwału odjazdu (`ITIMER_REAL` / `setitimer()`), oczekiwanie w `sigsuspend()` oraz wysyłanie sygnałów `SIGUSR1` (wymuszony odjazd do składu przy peronie) i `SIGUSR2` (zamknięcie stacji).
- `bin/kasa` – sprzedaż biletów na kierunek `A`/`B`, kontrola wieku/opieki, obsługa priorytetowa VIP oraz zapis rejestru `logs/kasa_rejestr.log`.
- `bin/maszynista` – obsługa puli `N` składów o pojemności `P` pasażerów i `R` rowerów, odjazdy co czas `T` (lub po `SIGUSR1`/`SIGUSR2`), kursy o różnym czasie `T_i` dla `A`/`B`, zmiana kierunku i domykanie kolejki `BoardReqMsg` (`IPC_NOWAIT`).
- `bin/pasazer` – generator oraz procesy pasażerów (w tym duety opiekun + dziecko `< 8` lat jako `seats_needed = 2`, bagaż podręczny lub rower, wybór najkrótszej kolejki do 3 wejść).

Zdarzenia symulacji zapisywane są do `logs/metro.log` i `logs/kasa_rejestr.log`.

## Kompilacja i uruchomienie
```bash
make
./bin/metro

make monitor
./bin/monitor
```
