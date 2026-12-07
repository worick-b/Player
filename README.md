> *Ultra-lightweight, hardware-accelerated media player for Windows — built in modern C++17 with DirectX 11, Windows Media Foundation, embedded `yt-dlp`, and ShawarmaUI.*

#### **Worick B. — Player** is a fast, zero-copy DirectX 11 video and audio player designed for instant local playback and direct web streaming (`yt-dlp`), featuring an auto-hiding translucent HUD, adaptive mini-player layouts, and self-updating embedded `yt-dlp` support.
---

## ✨ Key Features
* **Zero-Copy DirectX 11 + Media Foundation Pipeline:** Hardware-accelerated video decoding (`IMFMediaEngine` + `IMFDXGIDeviceManager`) transferring frames directly to the DXGI SwapChain backbuffer with smooth digital zoom (`1.0x`–`4.0x`) and drag-to-pan.
* **Built-In Web Streaming (`yt-dlp` Auto-Extract & Self-Update):** Extracts an embedded `yt-dlp.exe` package directly from the executable footer (`copy /b` ZIP or `YTDLPZIP` signature), resolves direct streams (`Auto`, `720p`, `480p`, or `Audio`-only mode), and silently updates itself in the background.
* **Adaptive Responsive HUD (`ShawarmaUI`):** 
* **Full Mode (`>= 940px`):** Complete single-row toolbar with seek bar, timecode preview tooltip, queue controls, quality/speed selectors, theme switcher, and volume slider. 
* **Compact Mode (`420px`–`939px`):** Balanced two-row layout for half-screen snapping. 
* **Mini-Player Mode (`< 420px`):** Essential controls pinned cleanly at the bottom.
* **5 Built-In Themes with Persistence:** Switch live between `Teal Gold`, `Neon Red`, `Cyber ​​Purple`, `Rose Gold`, and `Light Clean` with automatic Windows Registry persistence.
* **Queue & Multi-File Support:** Drag and drop multiple local files, add batches via `+Fila`, paste links/paths from clipboard (`Ctrl+V`), or launch files directly via Windows *"Open with..."*.
* **Boss Key & Power Management:** Instant mute + pause + minimize (`B` or Middle Mouse Click) and automatic screen sleep prevention (`SetThreadExecutionState`) during active video playback.
* **It's:** `A personal project, don't expect a dev master blaster (12" Version)`.
---

## ⌨️ Controls & Shortcuts
| Shortcut/Input | Action |
| :--- | :--- |
| **`Space`** | Play/Pause |
| **`Left` / `Right` Arrow** | Seek backward/forward `5s` |
| **`Up` / `Down` Arrow** | Volume up/down (`5%` steps) |
| **`Mouse Wheel`** | Volume up/down (`5%` steps) |
| **`Ctrl + Mouse Wheel`** | Digital video zoom (`1.0x` to `4.0x`) |
| **`Left Click + Drag`** | Pan zoomed video |
| **`R`** | Reset zoom and pan |
| **`M`** | Toggle Mute |
| **`F`** or **`Double Click`** | Toggle Fullscreen (`Esc` exits Fullscreen) |
| **`Ctrl + V`** | Play URL or file path from clipboard (`Ctrl+Shift+V` adds to queue) |
| **`B`** or **`Middle Click`** | Boss Key (pause, mute, and minimize immediately) |
---

## 🚀 Building (MinGW-w64 / GCC C++17)
1. **Compile the standalone executable** (place `ShawarmaUI.h`, `main.cpp`, and `resource.o` in the project directory):

```bash
g++ -Os -pipe -msse4.2 -fno-math-errno -fno-trapping-math -fno-rtti -ffunction-sections -fdata-sections -Wall -Wextra -Wno-unused-function -Wno-attributes -Wno-cast-function-type -Wno-ignored-qualifiers -s -std=c++17 main.cpp resource.o -o "Worick B. Player.exe" -Wl,--gc-sections -ld3d11 -ldxgi -lmfplat -lmfuuid -lmfreadwrite -lwinmm -ldwmapi -lole32 -luuid -lgdi32 -lmsimg32 -lshell32 -lcomdlg32 -ladvapi32 -municode -mwindows -static
```

2. *(Optional)* **Embed `yt-dlp.exe` directly into the executable** (using Windows built-in `tar.exe` and `copy /b`):

```cmd
tar.exe -a -c -f yt-dlp.zip yt-dlp.exe && copy /b "Worick B. Player.exe" + yt-dlp.zip "Worick B. Player.exe" >nul && del /f /q yt-dlp.zip
```
---

## 🛠️ Tech Stack
* **Language:** Modern C++17 (`std::array`, `std::vector`, `std::thread`, `Microsoft::WRL::ComPtr` — zero C-style arrays)
* **Graphics & Video:** Direct3D 11 (`IDXGISwapChain1`), Windows Media Foundation (`IMFMediaEngine`), Direct2D / DirectWrite
* **UI Overlay:** [ShawarmaUI](https://github.com/worick-b/ShawarmaUI) (Single-header C++17 GUI library)
