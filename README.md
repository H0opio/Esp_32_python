# ESP32 Touch Stream Deck

A DIY **Stream Deck + PC system monitor + media player** built on an **ESP32-C5** and an **ILI9341 320x240 touchscreen** (XPT2046 touch controller). A small Python script on your Windows PC talks to the ESP32 over USB serial.

## Features

- **App launcher pages** – big touch buttons that launch programs, games, or websites on your PC (Brave, VS Code, Discord, Steam, Terminal, Task Manager, Deadlock, YouTube Music, ...).
- **Multiple pages** – switch pages with the tab bar at the bottom (`APPS`, `MORE`, `MON`, `MUSIC`).
- **System monitor** – CPU load, RAM usage, CPU temperature. While a game is running, the temperature slot automatically switches to **live FPS**.
- **Media player** – shows the current track (title, artist, progress) of YouTube Music / any browser media session, with Prev / Play-Pause / Next buttons. Can open itself when music starts.
- **Built-in touch calibration** – saved in the ESP32's flash memory.
- **Connection indicator** – green dot in the header when the PC script is running, red when it is not.
- Neon dark UI with gradient header, glass-style buttons and segmented bars.

## Hardware

| Part | Notes |
|------|-------|
| ESP32-C5 DevKit (v2) | Any ESP32 with a free SPI bus should work with pin changes |
| 2.8" ILI9341 TFT, 320x240, with XPT2046 touch | The touch controller (`T_CS`, `T_CLK`, `T_DIN`, `T_DO`) is required for the buttons |
| USB cable | Used for power, flashing, and serial communication with the PC |

### Wiring

The display and touch controller share the same SPI bus.

| Display pin | ESP32-C5 GPIO |
|-------------|---------------|
| VCC / LED | 3V3 |
| GND | GND |
| SCK / T_CLK | 6 |
| MOSI (SDI) / T_DIN | 7 |
| MISO (SDO) / T_DO | 2 |
| CS | 23 |
| DC | 24 |
| RESET | not used in code (`-1`) – connect to 3V3 or the board's reset line |
| T_CS | 5 |
| T_IRQ | not used |

Pins are defined at the top of `main.cpp` (`TFT_SCK`, `TFT_MISO`, `TFT_MOSI`, `TFT_CS`, `TFT_DC`, `T_CS`). Change them to match your wiring.

## Repository layout (suggested)

```
.
├── firmware/
│   ├── platformio.ini
│   └── src/
│       └── main.cpp
├── pc/
│   └── deck.py
└── README.md
```

## 1. Flash the firmware

1. Install [Visual Studio Code](https://code.visualstudio.com/) and the [PlatformIO extension](https://platformio.org/install/ide?install=vscode).
2. Open the `firmware/` folder as a PlatformIO project.
3. Use a `platformio.ini` that builds for your ESP32-C5 board. The ESP32-C5 needs a recent Arduino-ESP32 3.x platform. Use the platform/board settings that already work for you, and make sure these libraries are listed:

   ```ini
   framework = arduino
   monitor_speed = 115200
   lib_deps =
       adafruit/Adafruit GFX Library
       adafruit/Adafruit ILI9341
   ```

   (`SPI` and `Preferences` are part of the ESP32 Arduino core, so no extra library is needed for touch.)

4. Click **Upload**.
5. **Close the PlatformIO Serial Monitor** afterwards. Only one program can use the serial port at a time.

### Touch calibration

When the board boots, a **STREAM DECK** splash screen is shown with a progress bar for ~2 seconds.

- **Touch the screen during the splash** to start calibration.
- Tap the two crosses (top-left, then bottom-right), holding your finger still for about half a second on each.
- The result is saved to flash and reused on every boot.

Recalibrate any time the same way.

Useful settings at the top of `main.cpp`:

| Setting | Meaning |
|---------|---------|
| `Z_THRESHOLD` | Touch pressure threshold. Lower it (e.g. `250`) if the screen feels unresponsive, raise it (e.g. `600`) if you get ghost touches |
| `TOUCH_DEBUG` | Set to `1` to print raw and calibrated touch coordinates to the serial port |
| `AUTO_PLAYER` | `1` = automatically switch to the MUSIC tab when music starts playing |

## 2. Set up the PC script (Windows)

The script requires **Windows 10/11** and **Python 3.9+**.

### Install dependencies

```bash
pip install pyserial psutil wmi unidecode winrt-runtime winrt-Windows.Media.Control winrt-Windows.Foundation winrt-Windows.Foundation.Collections
```

| Package | Used for |
|---------|----------|
| `pyserial` | Talking to the ESP32 |
| `psutil` | CPU / RAM usage and detecting running games |
| `wmi` | Reading CPU temperature from LibreHardwareMonitor |
| `unidecode` | Converting non-Latin track titles to ASCII (the display font only supports ASCII) |
| `winrt-*` | Reading and controlling the Windows media session |

### Optional tools

- **CPU temperature** – install [LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor), run it **as administrator**, and keep it running (it can stay in the tray). Without it, the temperature shows `--`.
- **Game FPS** – download the console version of [Intel PresentMon](https://github.com/GameTechDev/PresentMon/releases) and put it somewhere like `C:\Tools\PresentMon.exe`. FPS reading needs **administrator rights**, so run the script from an elevated terminal.

### Configure `deck.py`

Edit the settings block at the top of `pc/deck.py`:

```python
PORT = "COM5"                                   # your ESP32's COM port (Device Manager -> Ports)
BRAVE = r"C:\Program Files\BraveSoftware\Brave-Browser\Application\brave.exe"
PRESENTMON = r"C:\Tools\PresentMon.exe"
GAME_PROCESSES = {"project8.exe"}               # process names of games to measure FPS for (lowercase)
MEDIA_APP_HINT = "brave"                        # part of the app name that plays your music; "" = any app
```

**Button actions** are a dictionary of `button id -> shell command`. The ids match the `id` field of each button in `main.cpp`:

```python
ACTIONS = {
    0: f'start "" "{BRAVE}"',
    1: 'code',
    2: r'start "" "%LOCALAPPDATA%\Discord\Update.exe" --processStart Discord.exe',
    3: 'start steam:',
    4: 'start wt',
    5: 'start taskmgr',
    6: 'start steam://rungameid/1422450',                      # Deadlock
    7: f'start "" "{BRAVE}" --app=https://music.youtube.com',   # YouTube Music
}
```

> **Security note:** commands are run with `shell=True`. Only put commands you trust in `ACTIONS`.

### Run

```bash
python deck.py
```

If you want FPS readings, start the terminal as administrator first. The script reconnects automatically if you unplug and replug the ESP32.

## Customizing

### Add a button

In `main.cpp`, add an entry to one of the page arrays and increase that page's `count` in `decks[]`:

```cpp
const Button morePage[] = {
  {"DEADLOCK", 'D', RGB565(235, 64, 52), 6},
  {"YT MUSIC", 'Y', RGB565(255, 0, 80),  7},
  {"NEW BTN",  'N', RGB565(0, 200, 120), 8},   // label, letter, color, id
};
```

Then add the matching `8: '...'` command to `ACTIONS` in `deck.py`. A page holds up to 6 buttons (3 columns x 2 rows).

### Change colors

All colors are defined in the palette at the top of `main.cpp` (`ACCENT`, `ACCENT2`, `BG_COLOR`, ...). Use `RGB565(r, g, b)` with normal 0-255 values.

### Add a game for FPS

Open Task Manager while the game runs, find its process name (Details tab), and add it in lowercase to `GAME_PROCESSES`.

## Serial protocol

Plain text lines, 115200 baud, `\n` terminated.

**PC -> ESP32** (sent once per second)

| Line | Meaning |
|------|---------|
| `S\|cpu\|temp\|ram\|fps` | System stats. `fps` is `0` when no game is detected |
| `M\|state\|title\|artist\|progress` | Media info. `state`: `-1` nothing, `0` paused, `1` playing. `progress` is 0-100 |

**ESP32 -> PC**

| Line | Meaning |
|------|---------|
| `BTN:<id>` | A deck button was pressed |
| `MEDIA:PREV` / `MEDIA:PLAY` / `MEDIA:NEXT` | Media control buttons |

## Troubleshooting

| Problem | Fix |
|---------|-----|
| Taps hit the wrong button or are mirrored | Recalibrate (touch the screen during the splash) |
| Touches are missed or need a hard press | Lower `Z_THRESHOLD` |
| Random phantom touches | Raise `Z_THRESHOLD` and check the wiring/ground |
| `could not open port` / access denied | Close the PlatformIO Serial Monitor and any other program using the port |
| Red dot in the header | `deck.py` is not running or `PORT` is wrong |
| Temperature shows `--` | LibreHardwareMonitor is not running as administrator |
| FPS never appears | Run the terminal as administrator, check `PRESENTMON` path and `GAME_PROCESSES`. PresentMon command-line flags can differ between versions |
| Player shows "Nothing playing" | Set `MEDIA_APP_HINT = ""`, and make sure the browser is actually playing media |
| Weird characters in track names | The display font is ASCII only, so titles are transliterated |
| Deadlock button does nothing | Check the Steam app id in the `steam://rungameid/...` command |

## Notes and limitations

- The PC script is **Windows only** (media session, WMI and PresentMon are Windows technologies).
- The display font supports only basic Latin characters.
- Media progress depends on what the browser reports to Windows and may update irregularly.

## License

Add the license of your choice (for example MIT) here.
