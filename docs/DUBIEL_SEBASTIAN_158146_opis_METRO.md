# Opis projektu – Temat 11: Metro

## 1. Założenia i parametry symulacji
- Pula `N` pociągów o pojemności `P` pasażerów oraz `R` rowerów kursujących na trasie między kierunkami `A` i `B`.
- Trzy jednoosobowe wejścia do pociągu: 2 dla pasażerów z bagażem podręcznym oraz 1 (na końcu składu) dla pasażerów z rowerem.
- Odjazd składu ze stacji następuje co stały interwał czasu `T` (po upewnieniu się, że żadne wejście nie jest zajęte), a czas przejazdu `T_i` zależy od kierunku jazdy.
- Dzieci w wieku poniżej 8 lat podróżują wyłącznie pod opieką osoby dorosłej i zajmują osobne miejsce w składzie.
- Pasażerowie VIP (~0,5% dla każdego kierunku) posiadają wcześniejszy bilet i wchodzą na stację oraz do pociągu z pominięciem kolejki.

## 2. Mechanizmy systemowe i IPC
- **Procesy:** uruchamianie niezależnych modułów (`zawiadowca`, `kasa`, `maszynista`, `pasazer`) za pomocą `fork()` oraz `exec()`.
- **IPC (prawa dostępu `0600`):** pamięć dzielona (`shmget`) przechowująca stan stacji, peronu i pociągów, zestaw semaforów (`semget`) synchronizujący dostęp do zasobów i drzwi oraz kolejki komunikatów (`msgget`) do obsługi kasy i powiadomień.
- **Sygnały:** `SIGUSR1` (sygnał 1 – wcześniejszy odjazd niepełnego pociągu) oraz `SIGUSR2` (sygnał 2 – zamknięcie dworca i rozwiezienie pozostałych pasażerów).
