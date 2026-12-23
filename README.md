# FO2MP — Native Steam Multiplayer Bridge for FlatOut 2

> **Русский** | [English](#english)

Плагин (`winmm.dll`) для **Steam-версии FlatOut 2**, возвращающий полноценный мультиплеер без сторонних лаунчеров, VPN (Radmin/Hamachi), выделенных серверов и проброса портов.

### Возможности
- **100% родной интерфейс игры** — никаких сторонних окон и оверлеев.
- **Работает через вкладки «Онлайн» и «Локальная сеть»:**
  - Локальный эмулятор мастер-сервера GameSpy/OpenSpy (SB2 + QR2) связывает вкладку **«Сетевая игра → Онлайн»** напрямую со **Steam Matchmaking**.
  - Режим **«Сетевая игра → Локальная сеть»** также полностью поддерживается.
- **Общий список комнат по всему миру** — игроки с установленным модом видят открытые комнаты друг друга прямо в стандартном поиске.
- **Расширенные слоты до 15 игроков (`PLAYERS`, 2–15) и до 14 ботов (`AI BOTS`, 0–14):**
  - Встроенные пункты прямо в родном меню создания игры и в настройках лобби — поддерживаются режимы **Гонка** и **Дерби** с полноценной физикой, уроном, стартовой решёткой до 16 позиций и списком позиций.
  - Настройка сложности ботов **`AI SKILL`** (`EASY` / `NORMAL` / `HARD` / `PRO`).
- **Улучшенный сетевой стек для больших комнат:**
  - Сняты ограничения 2006 года на исходящую полосу (8 КБ/с → 256 КБ/с), размер пакета (746 → 970 байт) и частоту отправки (33 Гц → 50 Гц) для плавной синхронизации до 15 машин.
  - Автоматический fallback при занятых локальных портах QR2 (`27900`) и SB2 (`28910`).
- **Русский чат и улучшения интерфейса:**
  - Полноценный ввод кириллицы (включая `ё/Ё`) в чате лобби и текстовых полях.
  - Счётчики активных комнат и игроков (`ROOMS`) в главном и сетевом меню (отдельно для Online и LAN), отображение текущей версии и ненавязчивая проверка обновлений с GitHub.
  - Родной бейдж `POWERED BY STEAM RELAY` вместо устаревшего логотипа OpenSpy/GameSpy.
  - Количество ботов в комнате (`[X BOTS]`) отображается прямо в списке серверов.
- **Отображение пинга и статуса гонки родным шрифтом игры:**
  - `[XXms]` и `[IN RACE]` (если заезд уже идёт) рядом с названием комнаты в списке серверов;
  - `[XXms]` рядом с ником игроков при входе в лобби.
- **Низкий пинг + обход NAT (Steam Networking):**
  - Сначала пробуется прямое зашифрованное соединение **ICE P2P**;
  - при строгом NAT трафик автоматически идёт через **Steam Datagram Relay (SDR)**.

### Установка (для игроков)
1. Скачайте `winmm.dll` со страницы **[Releases](../../releases)**.
2. Положите `winmm.dll` в папку с игрой рядом с `FlatOut2.exe` (обычно `...\SteamLibrary\steamapps\common\FlatOut 2\`).
3. Запустите **FlatOut 2** через Steam (подождите 5–7 секунд в главном меню, чтобы Steam определил ближайшие узлы и пинг).
4. Откройте **Сетевая игра → Онлайн** (или **Локальная сеть**):
   - **Создать игру** — создаст публичную комнату в Steam.
   - **Поиск игр** — покажет активные комнаты с текущим пингом.

> **Совет по пингу и приватности:**
> - Для минимального пинга отключите VPN на время игры — тогда Steam сможет установить прямое P2P-соединение.
> - Если вы хотите полностью скрыть свой IP от других игроков (всегда использовать только Steam Relay), выберите **«Никогда»** в настройках Steam (*Настройки → В игре → Steam Networking*).

### Сборка из исходников (Windows, Win32 / x86)
FlatOut 2 — 32-битная игра, поэтому собирать DLL нужно строго под **x86 (Win32)**.

Требования:
- **Visual Studio / Build Tools** (MSVC x86, Windows SDK, CMake 3.20+)
- **Steamworks SDK** — распакуйте папку `sdk/` (с `sdk/public/steam/...`) в корень репозитория
- **MinHook** — поместите исходники [MinHook](https://github.com/TsudaKageyu/minhook) в `third_party/minhook`

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat" -host_arch=amd64 -arch=x86 -no_logo
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release
cmake --build build
```

Готовая библиотека появится в `build\winmm.dll`.

---

<a id="english"></a>
## English

A drop-in `winmm.dll` proxy plugin for the **Steam version of FlatOut 2** that restores native multiplayer without external launchers, VPN tools (Hamachi/Radmin), dedicated master servers, or port forwarding.

### Features
- **100% Native UI** — no third-party overlays or external windows.
- **Works in both Online and LAN menus:**
  - Built-in local GameSpy/OpenSpy master & QR2 responder bridges the native **Multiplayer → Online** menu directly to **Steam Matchmaking**.
  - **Multiplayer → LAN** discovery and hosting also work out of the box.
- **Worldwide public lobby list** — any player with this plugin sees active rooms directly in the in-game server browser.
- **Expanded 15-Player Lobbies (`PLAYERS`, 2–15) & Up to 14 AI Bots (`AI BOTS`, 0–14):**
  - Native options integrated directly into the Create Game and Lobby Options menus for **Race** and **Derby** modes, with expanded start grids, physics, damage, and leaderboard support.
  - Native **`AI SKILL`** setting (`EASY` / `NORMAL` / `HARD` / `PRO`).
- **Upgraded Networking for Large Rooms:**
  - Lifted legacy 2006 engine limits on upload bandwidth (8 KB/s → 256 KB/s), packet payload size (746 → 970 bytes), and net tickrate (33 Hz → 50 Hz) for smooth 15-car multiplayer.
  - Automatic port-conflict fallbacks for local QR2 (`27900`) and SB2 (`28910`) responders.
- **Cyrillic/Unicode Chat & Native UI Enhancements:**
  - Full Russian/Cyrillic keyboard input support in lobby chat and text fields.
  - Live `ROOMS` & player counters in menus (separate Online and LAN counts), current version label, and non-blocking GitHub update check.
  - Native `POWERED BY STEAM RELAY` badge replacing the legacy OpenSpy/GameSpy logo.
  - Bot count (`[X BOTS]`) shown directly in the server browser.
- **Native in-game ping & race status display:**
  - `[XXms]` and `[IN RACE]` (when a race is already underway) next to room names in the server list;
  - `[XXms]` next to player names upon joining a lobby.
- **Direct P2P + automatic Steam Relay fallback:**
  - Uses Steam Networking (`ICE P2P` first for lowest latency, falling back to **Steam Datagram Relay** behind strict NAT).

### Installation
1. Download `winmm.dll` from **[Releases](../../releases)**.
2. Copy `winmm.dll` into your FlatOut 2 installation directory next to `FlatOut2.exe`.
3. Launch **FlatOut 2** via Steam and wait ~5–7 seconds in the main menu for the Steam Relay network to initialize.
4. Go to **Multiplayer → Online** (or **LAN**) to host or join rooms.

### Building from Source (Windows, Win32 / x86)
FlatOut 2 is a 32-bit executable; build the DLL targeting **x86 (Win32)**.

Prerequisites:
- **Visual Studio / Build Tools** (MSVC x86, Windows SDK, CMake 3.20+)
- **Valve Steamworks SDK** placed in `sdk/` (so `sdk/public/steam/steam_api.h` exists)
- **[MinHook](https://github.com/TsudaKageyu/minhook)** placed in `third_party/minhook/`

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat" -host_arch=amd64 -arch=x86 -no_logo
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release
cmake --build build
```

The output DLL is produced at `build\winmm.dll`.

## License
[MIT](LICENSE)
