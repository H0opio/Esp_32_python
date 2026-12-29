# ESP32 Touch Stream Deck

A DIY **Stream Deck, system monitor, media player, Twitch chat viewer and desk clock** in one device. It runs on an **ESP32-C5** with a **320x240 ILI9341 touchscreen** (XPT2046 touch controller) and talks over USB serial to a small Python script on your PC (**Windows or Linux**).

Buttons are not hard-coded: you create and edit them on the PC with a built-in **Button Manager** (path, icon letter, color, shape, theme colors), and the PC pushes the layout to the device.

## Features

- **Slide-out menu** – a single menu button in the header opens a drawer with all pages. The header shows the current page, the time, and a connection indicator.
- **Launcher pages (APPS / MORE)** – up to 12 large touch buttons (2 pages x 6) that start programs, open websites or Steam games, or trigger system actions. An **ADD** tile on the screen opens the Button Manager on your PC.
- **Button Manager (PC GUI)** – add buttons by entering or browsing to a program path, choose the icon letter, **color** and **shape**, reorder buttons, pick a **theme** (accent colors for the whole UI) with a live preview.
- **System actions** – lock, sleep, volume, mute, media keys, screenshot (and show-desktop on Windows).
- **MONITOR** – CPU load, RAM usage and CPU temperature with segmented bars. While a game is running (Windows), the temperature slot switches to **live FPS**.
- **MUSIC** – now playing (title, artist, progress) with previous / play-pause / next. Works with YouTube Music in the browser or any media player that exposes the OS media session. The page can open automatically when music starts.
- **CHAT** – live **Twitch chat** (read anonymously, no login or token needed) with colored nicknames and an unread indicator.
- **CLOCK** – big clock with blinking colon, seconds bar and date. Also used as an **idle screensaver** (shown after a configurable time without touches; the first touch just wakes the screen).
- **Touch calibration** built in and stored in flash.
- **Auto-detects the serial port**, reconnects automatically, and writes a diagnostic log (`deck.log`) including the reason the ESP32 last restarted.

## Hardware

| Part | Notes |
|------|-------|
| ESP32-C5 DevKit | Other ESP32 boards should work after changing the pins |
| 2.8" ILI9341 TFT, 320x240, with XPT2046 touch | The touch controller is required for the buttons |
| USB cable | Power, flashing and serial communication |

### Wiring

The display and the touch controller share one SPI bus.

| Display pin | ESP32-C5 GPIO |
|-------------|---------------|
| VCC / LED (backlight) | 3V3 |
| GND | GND |
| SCK / T_CLK | 6 |
| MOSI (SDI) / T_DIN | 7 |
| MISO (SDO) / T_DO | 2 |
| CS | 23 |
| DC | 24 |
| RESET | not used by the code (`-1`) – connect it to 3V3 or the board's reset line |
| T_CS | 5 |
| T_IRQ | not used |

Pins are defined at the top of `firmware/src/main.cpp`. Change them to match your wiring.

## Repository layout

```
.
├── firmware/
│   ├── platformio.ini
│   └── src/
│       └── main.cpp
├── pc/
│   ├── deck.py
│   └── requirements.txt
├── .gitignore
└── README.md
```

`deck_config.json` (your buttons and settings) and `deck.log` are generated next to `deck.py` and are git-ignored, because they contain machine-specific paths.

## 1. Flash the firmware

1. Install [Visual Studio Code](https://code.visualstudio.com/) and the [PlatformIO extension](https://platformio.org/install/ide?install=vscode).
2. Open the `firmware/` folder as a PlatformIO project.
3. Use a `platformio.ini` that builds for your ESP32-C5 board. ESP32-C5 needs a recent Arduino-ESP32 3.x platform, so use the platform and board settings that already work for you. A starting point:

   ```ini
   [env:esp32-c5]
   ; adjust platform/board to a version that supports ESP32-C5
   platform = https://github.com/pioarduino/platform-espressif32/releases/download/stable/platform-espressif32.zip
   board = esp32-c5-devkitc-1
   framework = arduino
   monitor_speed = 115200
   lib_deps =
       adafruit/Adafruit GFX Library
       adafruit/Adafruit ILI9341
   ```

   The touch controller is read directly over SPI, so no touch library is needed. `SPI` and `Preferences` are part of the ESP32 Arduino core.

4. Click **Upload**.
5. **Close the PlatformIO Serial Monitor** afterwards. Only one program can use the serial port at a time.

### Touch calibration

On boot, a **STREAM DECK** splash with a progress bar is shown for ~2 seconds.

- **Touch the screen during the splash** to start calibration.
- Tap the two crosses (top-left, then bottom-right) and hold still for about half a second on each.
- The values are saved to flash and reused on every boot. Recalibrate any time the same way.

### Firmware settings

At the top of `main.cpp`:

| Setting | Meaning |
|---------|---------|
| `Z_THRESHOLD` | Touch pressure threshold. Lower it (e.g. `250`) if touches are missed, raise it (e.g. `600`) for phantom touches |
| `TOUCH_DEBUG` | `1` prints raw and calibrated touch coordinates to the serial port |
| `AUTO_PLAYER` | `1` = open the MUSIC page automatically when music starts |

## 2. Set up the PC script

Requires **Python 3.9+** on **Windows 10/11** or **Linux**.

### Windows

```bash
cd pc
pip install -r requirements.txt
python deck.py
```

Optional tools:

- **CPU temperature** – install [LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor), run it **as administrator** and keep it running (it can sit in the tray). Without it the temperature shows `--`.
- **Game FPS** – download the console version of [Intel PresentMon](https://github.com/GameTechDev/PresentMon/releases), put it e.g. at `C:\Tools\PresentMon.exe` and set `PRESENTMON` in `deck.py`. FPS needs **administrator rights**, so start `deck.py` from an elevated terminal. Set `GAME_PROCESSES` to the process names of your games (lowercase, find them in Task Manager).

For the best stability, disable USB power saving: *Device Manager -> USB Root Hub -> Power Management -> uncheck "Allow the computer to turn off this device to save power"*.

### Linux

Install system packages (Arch / Ubuntu):

```bash
# Arch
sudo pacman -S python-pyserial python-psutil python-unidecode tk playerctl libpulse
# Ubuntu / Debian
sudo apt install python3-serial python3-psutil python3-unidecode python3-tk playerctl pulseaudio-utils
```

Or use a virtual environment: `pip install -r requirements.txt` (the Windows-only packages are skipped automatically).

Allow your user to access the serial port, then **log out and in again**:

```bash
sudo usermod -aG dialout $USER     # Arch: use the "uucp" group
```

Run `python3 deck.py`. Notes:

- Temperature is read from kernel sensors (Intel `coretemp`, AMD `k10temp`).
- Volume and mute use `pactl` (PulseAudio / PipeWire), media keys and the player use `playerctl`.
- Run `playerctl -l` to see your player names and set `MEDIA_APP_HINT` accordingly (`""` = any player).
- **FPS is Windows-only** (PresentMon); on Linux the slot always shows the temperature.
- The Button Manager needs a graphical session. On a headless machine, edit `deck_config.json` by hand.
- If the port seems busy right after plugging in, `ModemManager` may be probing it: `sudo systemctl disable --now ModemManager`.

### `deck.py` settings

```python
PORT = "auto"                    # "auto" finds the ESP32; or "COM5" / "/dev/ttyACM0"
BRAVE = r"C:\Program Files\BraveSoftware\Brave-Browser\Application\brave.exe"   # Windows defaults
PRESENTMON = r"C:\Tools\PresentMon.exe"                                         # Windows only
GAME_PROCESSES = {"project8.exe"}                                               # Windows only
MEDIA_APP_HINT = "brave"         # part of the player's name; "" = any
```

## 3. Using the deck

| Action | How |
|--------|-----|
| Open the menu | Tap the menu button (top-left, three lines) |
| Switch page | Tap a page in the menu. Tap anywhere outside the menu to close it |
| Press a button | Tap it. A button flashes and the action runs on the PC |
| Add a button | Tap the **ADD** tile, which opens the Button Manager on the PC |
| Wake from the idle clock | Touch the screen once |

A dot on the menu button means there are unread chat messages. The dot in the top-right corner is green when the PC script is connected and red when it is not.

### Button Manager

Opened with the **ADD** tile, or manually:

```bash
python deck.py --manager
```

| Field | Meaning |
|-------|---------|
| Label | Text under the icon (max 12 characters, shown uppercase) |
| Letter on icon | One Latin character shown inside the icon |
| Icon color / shape | Any color; circle or square. A live preview is shown |
| Action type | See below |
| Path / target | What to run (Browse... helps for programs) |
| Arguments | Command-line arguments (programs only) |
| Deck theme | Two accent colors for the whole interface, or one of the presets |
| Stream chat | Enable Twitch chat and set the channel |
| Idle clock | Seconds without touch before the clock appears (`0` = off) |

Click **Save to deck**. The device updates within a second. The list order decides the page: buttons 1-6 are on APPS, 7-12 on MORE.

**Action types**

| Type | Example target |
|------|----------------|
| Program / file | `C:\Program Files\Mozilla Firefox\firefox.exe` or `/usr/bin/firefox` |
| Website (URL) | `https://music.youtube.com`, `steam://rungameid/1422450` |
| System action | Lock PC, Sleep PC, Mute, Volume up/down, Play/Pause, Next/Previous track, Screenshot (Windows also: Show desktop) |
| Shell command | Anything your shell accepts, e.g. `code .` |

> **Security note:** shell commands are executed as written. Only put commands you trust in the configuration.

### Configuration file

Everything is stored in `deck_config.json`:

```json
{
  "theme": { "accent": "#00E5FF", "accent2": "#FF40BE" },
  "buttons": [
    {
      "id": 1, "label": "BRAVE", "glyph": "B",
      "color": "#FB542B", "shape": "circle",
      "type": "program", "target": "C:\\Path\\To\\brave.exe", "args": ""
    }
  ],
  "chat": { "enabled": true, "channel": "your_channel" },
  "idle_clock_sec": 120
}
```

The file is created with sensible defaults on first run. The script watches it and re-sends the layout to the device when it changes, so manual edits apply automatically.

### Twitch chat

Enable it in the Button Manager and enter the channel name. The script joins the chat anonymously over TLS, so no account, token or API key is needed. The display font only supports ASCII, so non-Latin text is transliterated (requires `unidecode`) and emoji are dropped.

### Media player

- **Windows:** reads the OS media session (the one behind the volume flyout) using WinRT.
- **Linux:** reads MPRIS through `playerctl`.

## Serial protocol

Plain text lines, 115200 baud, terminated by `\n`.

**PC -> ESP32**

| Line | Meaning |
|------|---------|
| `S\|cpu\|temp\|ram\|fps` | System stats, once per second. `fps` is `0` when no game is detected |
| `M\|state\|title\|artist\|progress` | Media info. `state`: `-1` none, `0` paused, `1` playing. `progress` 0-100 |
| `C\|hour\|min\|sec\|date` | Current time. The ESP32 keeps counting on its own afterwards |
| `Y\|mode\|channel` | Chat status: `0` off, `1` connecting, `2` live |
| `H\|r\|g\|b\|nick\|text` | One chat message (`r,g,b` = nickname color) |
| `O\|idle_seconds` | Idle-clock timeout |
| `X` | Clear all buttons |
| `T\|r1\|g1\|b1\|r2\|g2\|b2` | Theme accent colors |
| `B\|slot\|id\|glyph\|shape\|r\|g\|b\|label` | Define one button |
| `D` | Layout complete, redraw |

**ESP32 -> PC**

| Line | Meaning |
|------|---------|
| `BTN:<id>` | A button was pressed |
| `MEDIA:PREV` / `MEDIA:PLAY` / `MEDIA:NEXT` | Player controls |
| `CMD:ADD` | The ADD tile was tapped (opens the Button Manager) |
| `REQ:LAYOUT` | The device asks for the button layout |
| `BOOT:<code>` | Reset reason after startup (diagnostics) |
| `DBG:...` | Free heap and uptime, every 30 s (written to `deck.log`) |

## Troubleshooting

| Problem | Fix |
|---------|-----|
| Taps hit the wrong place or are mirrored | Recalibrate (touch the screen during the splash) |
| Touches missed or need a hard press | Lower `Z_THRESHOLD` |
| Phantom touches | Raise `Z_THRESHOLD`, check wiring and ground |
| `could not open port` / permission denied | Close the PlatformIO Serial Monitor and anything else using the port. On Linux, add yourself to `dialout` / `uucp` |
| Red dot, "Waiting for PC..." | `deck.py` is not running, or `PORT` is wrong |
| Screen goes white / device restarts | See below |
| Temperature shows `--` | Windows: run LibreHardwareMonitor as administrator. Linux: your CPU sensor may not be recognized |
| FPS never appears | Windows only. Run the terminal as administrator and check `PRESENTMON` and `GAME_PROCESSES`. PresentMon flags can differ between versions |
| MUSIC says "Nothing playing" | Set `MEDIA_APP_HINT = ""` and make sure something is actually playing |
| Chat stays on "connecting..." | Check the channel name and that your network allows outgoing connections to `irc.chat.twitch.tv:6697` |
| Odd characters in titles/chat | The font is ASCII only, so text is transliterated |

### White screen or random restarts

`deck.py` opens the port with DTR/RTS off, but some USB-serial drivers still toggle the reset lines when a port is opened, which can restart the ESP32 (sometimes into bootloader mode). Check `deck.log` (next to `deck.py`): it records every connection, errors and the ESP32's **reset reason** on every start:

| Reason in the log | Likely cause |
|-------------------|--------------|
| external reset (RESET/DTR), USB | The PC restarted the board when opening the port. Try the other USB port of the devkit |
| firmware panic, watchdog | A firmware bug. Open an issue and include the log lines |
| brownout | Power problem. Use a better cable or a direct USB port (no hub) |
| `heap=` value steadily shrinking | Memory leak. Open an issue with the log |

## Limitations

- The display font supports only basic Latin characters.
- FPS measurement is Windows-only.
- The chat view supports Twitch only.
- Media progress depends on what the player reports to the OS and may update irregularly.
- Up to 12 buttons (2 pages of 6).

## Ideas

- Custom names for the two button pages
- Real application icons sent as bitmaps
- YouTube Live chat
- Linux FPS through MangoHud
- Swipe gestures for page switching

## License

Add a license of your choice (for example MIT) before publishing.
