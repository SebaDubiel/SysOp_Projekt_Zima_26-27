# Projekt SO – Temat 11: Metro

Wieloprocesowa symulacja stacji metra w języku C (POSIX / System V IPC) przeznaczona do uruchomienia na serwerze torus.

## Architektura procesów
- `bin/metro` – proces nadrzędny inicjalizujący zasoby IPC, walidujący argumenty i uruchamiający procesy potomne (`fork()` + `exec()`).
- `bin/zawiadowca` – zapowiedzi kierunku pociągów (`A`/`B`) oraz wysyłanie sygnałów sterujących (`SIGUSR1`, `SIGUSR2`).
- `bin/kasa` – sprzedaż biletów na kierunek `A`/`B`, rejestracja PID pasażerów oraz obsługa priorytetowa VIP (~0,5%).
- `bin/maszynista` – obsługa puli `N` składów o pojemności `P` pasażerów i `R` rowerów, odjazdy co czas `T`, przejazd `T_i` i zmiana kierunku.
- `bin/pasazer` – generowanie pasażerów (wiek, opieka dorosłego dla dzieci `< 8` lat, bagaż podręczny lub rower) i wybór najkrótszej kolejki do 3 wejść.

## Kompilacja i uruchomienie
```bash
make
./bin/metro

