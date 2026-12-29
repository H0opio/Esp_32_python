import asyncio
import ctypes
import json
import os
import queue
import random
import shlex
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import time
import traceback
from collections import deque
from datetime import datetime

import psutil
import serial
import serial.tools.list_ports

try:
    from unidecode import unidecode
except ImportError:
    unidecode = None

IS_WIN = sys.platform.startswith("win")

# Модулі, які існують лише у Windows (температура через LibreHardwareMonitor, медіа через winrt)
_hw = None
MediaManager = None
PlayStatus = None
if IS_WIN:
    try:
        import wmi
        _hw = wmi.WMI(namespace=r"root\LibreHardwareMonitor")
    except Exception:
        _hw = None
    try:
        from winrt.windows.media.control import (
            GlobalSystemMediaTransportControlsSessionManager as MediaManager,
            GlobalSystemMediaTransportControlsSessionPlaybackStatus as PlayStatus,
        )
    except ImportError:
        MediaManager = None

# ================== НАЛАШТУВАННЯ ==================
PORT = "auto"          # "auto" = знайти ESP32 сам; або вручну: "COM5" / "/dev/ttyACM0"
BAUD = 115200

# Тільки Windows:
BRAVE = r"C:\Program Files\BraveSoftware\Brave-Browser\Application\brave.exe"
PRESENTMON = r"C:\Tools\PresentMon.exe"
GAME_PROCESSES = {"project8.exe"}          # процеси ігор для FPS (малими літерами)

# Частина назви програми-плеєра. Windows: "brave". Linux: дивись `playerctl -l`; "" = будь-який
MEDIA_APP_HINT = "brave" if IS_WIN else ""

MAX_BUTTONS = 12                           # 2 сторінки по 6 кнопок
CONFIG_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "deck_config.json")
# ==================================================

# USB-чипи, які бувають на платах ESP32: Espressif (native USB), CP210x, CH340, FTDI
ESP_VIDS = {0x303A, 0x10C4, 0x1A86, 0x0403}


def find_port():
    if PORT != "auto":
        return PORT
    for p in serial.tools.list_ports.comports():
        if p.vid in ESP_VIDS:
            return p.device
    return None


# ---------- Лог, помилки порту, відкриття порту ----------
LOG_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "deck.log")

# Причини перезавантаження ESP32 (esp_reset_reason_t)
BOOT_REASONS = {0: "невідомо", 1: "увімкнення живлення", 2: "зовнішній скид (RESET/DTR)",
                3: "програмний перезапуск", 4: "ПАДІННЯ ПРОШИВКИ (panic)", 5: "watchdog (переривання)",
                6: "watchdog (завдання)", 7: "watchdog", 8: "сон", 9: "ПРОСІДАННЯ ЖИВЛЕННЯ (brownout)",
                10: "SDIO", 11: "USB", 12: "JTAG", 13: "eFuse", 14: "збій живлення", 15: "CPU lockup"}


def log(msg, console=True):
    line = f"{datetime.now():%Y-%m-%d %H:%M:%S} {msg}"
    if console:
        print(line)
    try:
        if os.path.exists(LOG_PATH) and os.path.getsize(LOG_PATH) > 500_000:
            os.replace(LOG_PATH, LOG_PATH + ".old")
        with open(LOG_PATH, "a", encoding="utf-8") as f:
            f.write(line + "\n")
    except OSError:
        pass


class PortLost(Exception):
    """Втрачено зв'язок саме з послідовним портом (а не збій іншої частини скрипта)."""


def w(ser, text):
    try:
        ser.write(text.encode())
    except (serial.SerialException, OSError) as e:
        raise PortLost(str(e))


def open_port(port):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = BAUD
    ser.timeout = 1
    ser.write_timeout = 2          # якщо ESP32 зависла, write не блокується назавжди
    ser.dtr = False                # не смикаємо лінії скидання ESP32 при відкритті порту
    ser.rts = False
    ser.open()
    return ser


# ---------- Конфіг кнопок ----------
def _btn(id_, label, glyph, color, shape, kind, target, args=""):
    return {"id": id_, "label": label, "glyph": glyph, "color": color,
            "shape": shape, "type": kind, "target": target, "args": args}


def _which(*names):
    for n in names:
        if shutil.which(n):
            return n
    return None


def default_config():
    theme = {"accent": "#00E5FF", "accent2": "#FF40BE"}
    if IS_WIN:
        buttons = [
            _btn(1, "BRAVE", "B", "#FB542B", "circle", "program", BRAVE),
            _btn(2, "VS CODE", "V", "#007ACC", "circle", "command", "code"),
            _btn(3, "DISCORD", "D", "#5865F2", "circle", "command",
                 r'start "" "%LOCALAPPDATA%\Discord\Update.exe" --processStart Discord.exe'),
            _btn(4, "STEAM", "S", "#66C0F4", "circle", "url", "steam://open/main"),
            _btn(5, "TERM", "T", "#50FA7B", "circle", "command", "start wt"),
            _btn(6, "TASKS", "M", "#FFB800", "circle", "command", "start taskmgr"),
            _btn(7, "DEADLOCK", "D", "#EB4034", "circle", "url", "steam://rungameid/1422450"),
            _btn(8, "YT MUSIC", "Y", "#FF0050", "circle", "command",
                 f'start "" "{BRAVE}" --app=https://music.youtube.com'),
        ]
    else:
        browser = _which("brave", "brave-browser", "google-chrome-stable", "chromium", "firefox")
        term = _which("kitty", "alacritty", "gnome-terminal", "konsole", "xfce4-terminal", "xterm") or "xterm"
        monitor = _which("gnome-system-monitor", "plasma-systemmonitor", "xfce4-taskmanager") \
            or f"{term} -e htop"
        if browser and browser != "firefox":
            yt = f"{browser} --app=https://music.youtube.com"      # окреме вікно без вкладок
        else:
            yt = "xdg-open https://music.youtube.com"
        buttons = [
            _btn(1, "BROWSER", "B", "#FB542B", "circle", "command", browser or "xdg-open https://duckduckgo.com"),
            _btn(2, "VS CODE", "V", "#007ACC", "circle", "command", "code"),
            _btn(3, "DISCORD", "D", "#5865F2", "circle", "command", "discord"),
            _btn(4, "STEAM", "S", "#66C0F4", "circle", "url", "steam://open/main"),
            _btn(5, "TERM", "T", "#50FA7B", "circle", "command", term),
            _btn(6, "TASKS", "M", "#FFB800", "circle", "command", monitor),
            _btn(7, "DEADLOCK", "D", "#EB4034", "circle", "url", "steam://rungameid/1422450"),
            _btn(8, "YT MUSIC", "Y", "#FF0050", "circle", "command", yt),
        ]
    return {"theme": theme, "buttons": buttons,
            "chat": {"enabled": False, "channel": ""}, "idle_clock_sec": 120}


def save_config(cfg):
    tmp = CONFIG_PATH + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False, indent=2)
    os.replace(tmp, CONFIG_PATH)               # атомарно: другий процес ніколи не прочитає половину файлу


def load_config():
    if not os.path.exists(CONFIG_PATH):
        cfg = default_config()
        save_config(cfg)
        return cfg
    try:
        with open(CONFIG_PATH, encoding="utf-8") as f:
            cfg = json.load(f)
    except (json.JSONDecodeError, OSError):
        return default_config()
    cfg.setdefault("theme", {"accent": "#00E5FF", "accent2": "#FF40BE"})
    cfg.setdefault("buttons", [])
    cfg.setdefault("chat", {"enabled": False, "channel": ""})
    cfg.setdefault("idle_clock_sec", 120)
    return cfg


def next_id(cfg):
    return max([b.get("id", 0) for b in cfg["buttons"]] + [0]) + 1


def hex_rgb(h):
    try:
        h = h.lstrip("#")
        return int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16)
    except (ValueError, IndexError, AttributeError):
        return 255, 255, 255


def _fg_for(hex_color):
    r, g, b = hex_rgb(hex_color)
    return "#000000" if (r * 299 + g * 587 + b * 114) / 1000 > 140 else "#FFFFFF"


# ---------- Запуск процесів ----------
def _spawn(cmd, shell=False):
    """Запускає програму й не чекає її завершення."""
    if IS_WIN:
        subprocess.Popen(cmd, shell=shell)
    else:
        # окрема сесія: програма переживе скрипт і не отримує його сигналів
        subprocess.Popen(cmd, shell=shell, start_new_session=True,
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)


def open_url(url):
    if IS_WIN:
        os.startfile(url)
    else:
        _spawn(["xdg-open", url])


# ---------- Системні дії ----------
def _sh(cmd):
    return lambda: _spawn(cmd, shell=True)


if IS_WIN:
    def press_keys(*vks, repeat=1):
        user32 = ctypes.windll.user32
        for _ in range(repeat):
            for vk in vks:
                user32.keybd_event(vk, 0, 0, 0)            # натиснути
            for vk in reversed(vks):
                user32.keybd_event(vk, 0, 2, 0)            # відпустити

    SYSTEM_ACTIONS = {
        "Lock PC": lambda: ctypes.windll.user32.LockWorkStation(),
        # Якщо в системі ввімкнена гібернація, цей виклик може її використати замість сну
        "Sleep PC": lambda: subprocess.Popen("rundll32.exe powrprof.dll,SetSuspendState 0,1,0", shell=True),
        "Mute": lambda: press_keys(0xAD),
        "Volume up": lambda: press_keys(0xAF, repeat=5),
        "Volume down": lambda: press_keys(0xAE, repeat=5),
        "Play / Pause": lambda: press_keys(0xB3),
        "Next track": lambda: press_keys(0xB0),
        "Previous track": lambda: press_keys(0xB1),
        "Show desktop": lambda: press_keys(0x5B, 0x44),               # Win+D
        "Screenshot (Win+Shift+S)": lambda: press_keys(0x5B, 0x10, 0x53),
    }
else:
    # Потрібні: libpulse/pulseaudio-utils (pactl), playerctl, systemd (loginctl, systemctl)
    SYSTEM_ACTIONS = {
        "Lock PC": _sh("loginctl lock-session"),
        "Sleep PC": _sh("systemctl suspend"),
        "Mute": _sh("pactl set-sink-mute @DEFAULT_SINK@ toggle"),
        "Volume up": _sh("pactl set-sink-volume @DEFAULT_SINK@ +5%"),
        "Volume down": _sh("pactl set-sink-volume @DEFAULT_SINK@ -5%"),
        "Play / Pause": _sh("playerctl play-pause"),
        "Next track": _sh("playerctl next"),
        "Previous track": _sh("playerctl previous"),
        "Screenshot": _sh("gnome-screenshot -i || spectacle -r || flameshot gui"),
    }


def run_button(btn):
    kind = btn.get("type", "program")
    target = btn.get("target", "").strip()
    args = btn.get("args", "").strip()
    print(f"Кнопка '{btn.get('label')}' ({kind}): {target} {args}")
    try:
        if kind == "program":
            if IS_WIN:
                cmd = f'start "" "{target.strip(chr(34))}"' + (f" {args}" if args else "")
                subprocess.Popen(cmd, shell=True)
            else:
                _spawn([target.strip('"')] + shlex.split(args))
        elif kind == "url":
            open_url(target)
        elif kind == "system":
            SYSTEM_ACTIONS[target]()
        elif kind == "command":
            _spawn(target, shell=True)
    except Exception as e:
        print("Помилка запуску:", e)


def press(button_id):
    for b in load_config()["buttons"]:
        if b.get("id") == button_id:
            run_button(b)
            return
    print(f"Кнопка з id {button_id} не знайдена в конфігу")


# ---------- Текст для екрана (лише ASCII) ----------
def clean(text, n=24):
    text = text or ""
    if unidecode:
        text = unidecode(text)
    else:
        text = text.encode("ascii", "ignore").decode()
    return text.replace("|", " ").replace("\n", " ").strip()[:n]


# ---------- Відправка кнопок і теми на ESP32 ----------
def send_layout(ser, cfg):
    def tx(line):
        w(ser, line + "\n")
        time.sleep(0.02)                       # невелика пауза, щоб не переповнити буфер ESP32

    r1, g1, b1 = hex_rgb(cfg["theme"].get("accent", "#00E5FF"))
    r2, g2, b2 = hex_rgb(cfg["theme"].get("accent2", "#FF40BE"))

    tx("X")
    tx(f"T|{r1}|{g1}|{b1}|{r2}|{g2}|{b2}")
    tx(f"O|{int(cfg.get('idle_clock_sec', 120))}")
    for slot, b in enumerate(cfg["buttons"][:MAX_BUTTONS]):
        label = clean(b.get("label", ""), 12).upper() or "BTN"
        glyph = clean(b.get("glyph", ""), 1).upper() or label[:1] or "?"
        shape = 1 if b.get("shape") == "square" else 0
        r, g, bl = hex_rgb(b.get("color", "#FFFFFF"))
        tx(f"B|{slot}|{b.get('id', 0)}|{glyph}|{shape}|{r}|{g}|{bl}|{label}")
    tx("D")
    print(f"Надіслано кнопок: {min(len(cfg['buttons']), MAX_BUTTONS)}")


# ---------- Температура ----------
def get_temp():
    if IS_WIN:                                 # потрібен запущений LibreHardwareMonitor
        if _hw is None:
            return None
        try:
            temps = {s.Name: s.Value for s in _hw.Sensor()
                     if s.SensorType == "Temperature" and "CPU" in s.Name}
        except Exception:
            return None
        if not temps:
            return None
        return int(temps.get("CPU Package", max(temps.values())))

    # Linux: psutil читає датчики ядра (coretemp = Intel, k10temp = AMD)
    try:
        sensors = psutil.sensors_temperatures()
    except (AttributeError, OSError):
        return None
    for key in ("coretemp", "k10temp", "zenpower", "cpu_thermal", "acpitz"):
        entries = sensors.get(key)
        if not entries:
            continue
        for e in entries:
            if any(w in (e.label or "") for w in ("Package", "Tctl", "Tdie")):
                return int(e.current)
        return int(max(e.current for e in entries))
    return None


# ---------- FPS через PresentMon (лише Windows) ----------
class FpsMonitor:
    def __init__(self):
        self._proc = None
        self._frames = deque(maxlen=60)
        self._last_frame = 0.0
        self._next_try = 0.0

    @staticmethod
    def _find_game():
        for p in psutil.process_iter(["name"]):
            name = (p.info["name"] or "").lower()
            if name in GAME_PROCESSES:
                return name
        return None

    def update(self):
        """Викликати раз на секунду: запускає/зупиняє PresentMon залежно від гри."""
        if not IS_WIN:
            return                             # на Linux FPS не вимірюється
        game = self._find_game()

        if self._proc and self._proc.poll() is not None:
            self._proc = None

        if game and self._proc is None and time.time() > self._next_try \
                and os.path.exists(PRESENTMON):
            self._next_try = time.time() + 10
            self._start(game)
        elif not game and self._proc:
            self.close()

    def _start(self, game):
        self._frames.clear()
        try:
            self._proc = subprocess.Popen(
                [PRESENTMON, "--process_name", game, "--output_stdout",
                 "--no_console_stats", "--stop_existing_session"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                creationflags=subprocess.CREATE_NO_WINDOW)
        except OSError as e:
            self._proc = None
            self._next_try = time.time() + 60
            log(f"PresentMon не запустився ({e}). Для FPS запусти скрипт від адміністратора.")
            return
        threading.Thread(target=self._read, args=(self._proc,), daemon=True).start()

    def _read(self, proc):
        col = None
        for line in proc.stdout:
            parts = line.strip().split(",")
            if col is None:
                for name in ("FrameTime", "MsBetweenPresents"):
                    if name in parts:
                        col = parts.index(name)
                        break
                continue
            try:
                self._frames.append(float(parts[col]))
            except (ValueError, IndexError):
                continue
            self._last_frame = time.time()

    def close(self):
        if self._proc:
            self._proc.terminate()
            self._proc = None
        self._frames.clear()

    @property
    def fps(self) -> int:
        if not self._frames or time.time() - self._last_frame > 2:
            return 0
        try:
            frames = list(self._frames)
            return round(1000 / (sum(frames) / len(frames)))
        except (RuntimeError, ZeroDivisionError):
            return 0


# ---------- Медіа: Windows (системний медіа-сеанс) ----------
async def _get_session():
    manager = await MediaManager.request_async()
    for s in manager.get_sessions():
        if MEDIA_APP_HINT in s.source_app_user_model_id.lower():
            return s
    return None


async def _read_media_win():
    session = await _get_session()
    if session is None:
        return -1, "", "", 0
    status = session.get_playback_info().playback_status
    if status in (PlayStatus.CLOSED, PlayStatus.STOPPED):
        return -1, "", "", 0
    props = await session.try_get_media_properties_async()
    tl = session.get_timeline_properties()
    total = (tl.end_time - tl.start_time).total_seconds()
    pct = int(100 * tl.position.total_seconds() / total) if total > 0 else 0
    state = 1 if status == PlayStatus.PLAYING else 0
    return state, clean(props.title), clean(props.artist), max(0, min(100, pct))


async def _media_command_win(cmd):
    session = await _get_session()
    if session is None:
        return
    if cmd == "PLAY":
        await session.try_toggle_play_pause_async()
    elif cmd == "NEXT":
        await session.try_skip_next_async()
    elif cmd == "PREV":
        await session.try_skip_previous_async()


# ---------- Медіа: Linux (MPRIS через playerctl) ----------
def _playerctl(*args):
    cmd = ["playerctl"]
    if MEDIA_APP_HINT:
        cmd += ["-p", MEDIA_APP_HINT]
    try:
        res = subprocess.run(cmd + list(args), capture_output=True, text=True, timeout=2)
    except (FileNotFoundError, subprocess.TimeoutExpired):
        return None
    return res.stdout.strip() if res.returncode == 0 else None


def _read_media_linux():
    status = _playerctl("status")
    if status not in ("Playing", "Paused"):
        return -1, "", "", 0
    title = _playerctl("metadata", "title") or ""
    artist = _playerctl("metadata", "artist") or ""
    pct = 0
    try:
        position = float(_playerctl("position"))                          # секунди
        length = float(_playerctl("metadata", "mpris:length")) / 1_000_000  # мікросекунди -> секунди
        if length > 0:
            pct = int(100 * position / length)
    except (TypeError, ValueError):
        pass
    state = 1 if status == "Playing" else 0
    return state, clean(title), clean(artist), max(0, min(100, pct))


def read_media():
    try:
        if IS_WIN:
            if MediaManager is None:
                return -1, "", "", 0
            return asyncio.run(asyncio.wait_for(_read_media_win(), 3))
        return _read_media_linux()
    except Exception:
        return -1, "", "", 0


def media_command(cmd):
    try:
        if IS_WIN:
            if MediaManager is not None:
                asyncio.run(asyncio.wait_for(_media_command_win(cmd), 3))
        else:
            action = {"PLAY": "play-pause", "NEXT": "next", "PREV": "previous"}.get(cmd)
            if action:
                _playerctl(action)
    except Exception as e:
        print("Помилка медіа-команди:", e)


# ---------- Чат Twitch (читання без авторизації) ----------
_FALLBACK_COLORS = [(255, 99, 71), (30, 144, 255), (50, 205, 50), (255, 165, 0),
                    (186, 85, 211), (0, 206, 209), (255, 105, 180), (154, 205, 50)]


def user_color(name, tag):
    if tag.startswith("#") and len(tag) == 7:
        r, g, b = hex_rgb(tag)
    else:
        r, g, b = _FALLBACK_COLORS[sum(map(ord, name)) % len(_FALLBACK_COLORS)]
    if (r * 299 + g * 587 + b * 114) / 1000 < 110:          # темні кольори на темному фоні не видно
        r, g, b = (int(c + (255 - c) * 0.45) for c in (r, g, b))
    return r, g, b


class ChatClient:
    """Підключається до чату Twitch як анонім (justinfan) і складає повідомлення в чергу."""

    def __init__(self):
        self.q = queue.Queue(maxsize=100)
        self.channel = ""
        self.connected = False
        self._stop = threading.Event()

    def configure(self, enabled, channel):
        channel = (channel or "").strip().lstrip("#").lower() if enabled else ""
        if channel == self.channel:
            return
        self.stop()
        self.channel = channel
        if channel:
            self._stop = threading.Event()
            threading.Thread(target=self._run, args=(self._stop, channel), daemon=True).start()

    def stop(self):
        self._stop.set()
        self.connected = False

    @property
    def mode(self):                      # 0 вимкнено, 1 підключення, 2 онлайн
        if not self.channel:
            return 0
        return 2 if self.connected else 1

    def _run(self, stop, channel):
        delay = 2
        while not stop.is_set():
            try:
                ctx = ssl.create_default_context()
                with socket.create_connection(("irc.chat.twitch.tv", 6697), timeout=10) as raw:
                    with ctx.wrap_socket(raw, server_hostname="irc.chat.twitch.tv") as s:
                        s.settimeout(1.0)

                        def send(line):
                            s.sendall((line + "\r\n").encode())

                        send("PASS SCHMOOPIIE")                          # анонімний вхід
                        send(f"NICK justinfan{random.randint(10000, 99999)}")
                        send("CAP REQ :twitch.tv/tags")                  # щоб отримати колір ніка
                        send(f"JOIN #{channel}")
                        delay = 2
                        buf = b""
                        while not stop.is_set():
                            try:
                                data = s.recv(4096)
                            except socket.timeout:
                                continue
                            if not data:
                                break
                            buf += data
                            while b"\r\n" in buf:
                                line, buf = buf.split(b"\r\n", 1)
                                self._handle(line.decode("utf-8", "ignore"), send)
            except OSError:
                pass
            self.connected = False
            stop.wait(delay)
            delay = min(delay * 2, 30)

    def _handle(self, line, send):
        if line.startswith("PING"):
            send("PONG :tmi.twitch.tv")
            return
        tags = {}
        if line.startswith("@"):
            tag_str, _, line = line.partition(" ")
            for kv in tag_str[1:].split(";"):
                k, _, v = kv.partition("=")
                tags[k] = v
        parts = line.split(" ", 3)
        if len(parts) >= 2 and parts[1] == "001":                        # привітання сервера = вхід успішний
            self.connected = True
        elif len(parts) >= 4 and parts[1] == "PRIVMSG":
            text = parts[3][1:] if parts[3].startswith(":") else parts[3]
            text = text.replace("\x01ACTION ", "").replace("\x01", "")  # "/me ..."
            user = tags.get("display-name") or parts[0].split("!")[0].lstrip(":")
            self._push(user, tags.get("color", ""), text)

    def _push(self, user, color_tag, text):
        name = clean(user, 16) or "?"
        msg = clean(text, 150)
        if not msg:                                                      # лише емодзі тощо
            return
        item = (name, user_color(name, color_tag), msg)
        try:
            self.q.put_nowait(item)
        except queue.Full:
            try:
                self.q.get_nowait()
                self.q.put_nowait(item)
            except (queue.Empty, queue.Full):
                pass


def flush_chat(ser, chat):
    while chat.q.qsize() > 20:                                           # великий потік: лишаємо свіже
        try:
            chat.q.get_nowait()
        except queue.Empty:
            break
    for _ in range(4):                                                   # не більше 4 за раз
        try:
            name, (r, g, b), text = chat.q.get_nowait()
        except queue.Empty:
            break
        w(ser, f"H|{r}|{g}|{b}|{name}|{text}\n")


# ---------- Менеджер кнопок (окреме вікно) ----------
_manager_proc = None


def launch_manager():
    """Відкриває менеджер окремим процесом (щоб tkinter не заважав основному циклу)."""
    global _manager_proc
    if _manager_proc and _manager_proc.poll() is None:
        return                                 # вже відкритий
    _manager_proc = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--manager"])


def run_manager():
    import tkinter as tk
    from tkinter import ttk, colorchooser, filedialog, messagebox

    cfg = load_config()
    dirty = [False]
    loading = [False]
    sel = [None]

    TYPES = {"Program / file": "program", "Website (URL)": "url",
             "System action": "system", "Shell command": "command"}
    TYPE_NAMES = {v: k for k, v in TYPES.items()}
    PRESETS = {"Neon": ("#00E5FF", "#FF40BE"), "Matrix": ("#00E676", "#00B0FF"),
               "Sunset": ("#FFAB00", "#FF1744"), "Violet": ("#B388FF", "#18FFFF")}

    root = tk.Tk()
    root.title("Stream Deck - Button Manager")
    root.resizable(False, False)
    pad = {"padx": 6, "pady": 4}

    v_label = tk.StringVar()
    v_glyph = tk.StringVar()
    v_color = tk.StringVar(value="#00E5FF")
    v_shape = tk.StringVar(value="circle")
    v_type = tk.StringVar(value=TYPE_NAMES["program"])
    v_target = tk.StringVar()
    v_args = tk.StringVar()
    status = tk.StringVar(value="")

    # --- ліва частина: список кнопок ---
    left = ttk.Frame(root)
    left.grid(row=0, column=0, sticky="ns", padx=10, pady=10)
    listbox = tk.Listbox(left, width=24, height=14, exportselection=False)
    listbox.pack()
    row = ttk.Frame(left)
    row.pack(pady=(6, 0))
    ttk.Button(row, text="Up", width=8, command=lambda: move(-1)).grid(row=0, column=0, padx=2)
    ttk.Button(row, text="Down", width=8, command=lambda: move(1)).grid(row=0, column=1, padx=2)
    ttk.Button(left, text="+ New button", command=lambda: new_button()).pack(fill="x", pady=(6, 0))
    ttk.Button(left, text="Delete", command=lambda: delete_button()).pack(fill="x", pady=(4, 0))

    # --- права частина: форма ---
    right = ttk.Frame(root)
    right.grid(row=0, column=1, sticky="n", padx=(0, 10), pady=10)

    ttk.Label(right, text="Label").grid(row=0, column=0, sticky="w", **pad)
    e_label = ttk.Entry(right, textvariable=v_label, width=24)
    e_label.grid(row=0, column=1, columnspan=2, sticky="w", **pad)

    ttk.Label(right, text="Letter on icon").grid(row=1, column=0, sticky="w", **pad)
    ttk.Entry(right, textvariable=v_glyph, width=4).grid(row=1, column=1, sticky="w", **pad)

    ttk.Label(right, text="Icon color").grid(row=2, column=0, sticky="w", **pad)
    btn_color = tk.Button(right, text="pick", width=10, command=lambda: pick_color())
    btn_color.grid(row=2, column=1, sticky="w", **pad)

    ttk.Label(right, text="Icon shape").grid(row=3, column=0, sticky="w", **pad)
    ttk.Combobox(right, textvariable=v_shape, values=["circle", "square"],
                 state="readonly", width=10).grid(row=3, column=1, sticky="w", **pad)

    ttk.Label(right, text="Action type").grid(row=4, column=0, sticky="w", **pad)
    ttk.Combobox(right, textvariable=v_type, values=list(TYPES), state="readonly",
                 width=18).grid(row=4, column=1, columnspan=2, sticky="w", **pad)

    ttk.Label(right, text="Path / target").grid(row=5, column=0, sticky="w", **pad)
    e_target = ttk.Entry(right, textvariable=v_target, width=40)
    e_target.grid(row=5, column=1, columnspan=2, sticky="w", **pad)
    combo_system = ttk.Combobox(right, textvariable=v_target, values=list(SYSTEM_ACTIONS),
                                state="readonly", width=37)
    browse_btn = ttk.Button(right, text="Browse...", command=lambda: browse())
    browse_btn.grid(row=5, column=3, sticky="w", **pad)

    ttk.Label(right, text="Arguments").grid(row=6, column=0, sticky="w", **pad)
    e_args = ttk.Entry(right, textvariable=v_args, width=40)
    e_args.grid(row=6, column=1, columnspan=2, sticky="w", **pad)

    preview = tk.Canvas(right, width=110, height=110, bg="#0B0D16", highlightthickness=0)
    preview.grid(row=0, column=3, rowspan=4, padx=10, pady=4)

    theme = ttk.LabelFrame(right, text="Deck theme (colors of the whole screen)")
    theme.grid(row=7, column=0, columnspan=4, sticky="we", pady=10)
    btn_a1 = tk.Button(theme, text="Accent 1", width=10, command=lambda: pick_theme("accent"))
    btn_a2 = tk.Button(theme, text="Accent 2", width=10, command=lambda: pick_theme("accent2"))
    btn_a1.grid(row=0, column=0, padx=6, pady=6)
    btn_a2.grid(row=0, column=1, padx=6, pady=6)
    for i, (name, (a, b)) in enumerate(PRESETS.items()):
        tk.Button(theme, text=name, width=8,
                  command=lambda a=a, b=b: set_theme(a, b)).grid(row=0, column=2 + i, padx=3)

    v_chat_on = tk.BooleanVar(value=bool(cfg["chat"].get("enabled", False)))
    v_chat_ch = tk.StringVar(value=cfg["chat"].get("channel", ""))
    v_idle = tk.StringVar(value=str(cfg.get("idle_clock_sec", 120)))
    extra = ttk.LabelFrame(right, text="Stream chat and screen")
    extra.grid(row=8, column=0, columnspan=4, sticky="we", pady=(0, 10))
    ttk.Checkbutton(extra, text="Show Twitch chat", variable=v_chat_on).grid(
        row=0, column=0, padx=6, pady=4, sticky="w")
    ttk.Label(extra, text="Channel").grid(row=0, column=1, padx=(14, 4))
    ttk.Entry(extra, textvariable=v_chat_ch, width=22).grid(row=0, column=2, padx=4)
    ttk.Label(extra, text="Show clock after idle (seconds, 0 = off)").grid(
        row=1, column=0, columnspan=2, padx=6, pady=4, sticky="w")
    ttk.Spinbox(extra, from_=0, to=3600, increment=30, textvariable=v_idle, width=6).grid(
        row=1, column=2, padx=4, sticky="w")

    ttk.Button(right, text="Save to deck", command=lambda: save()).grid(
        row=9, column=3, sticky="e", padx=6, pady=4)
    ttk.Label(right, textvariable=status).grid(row=9, column=0, columnspan=3, sticky="w", **pad)

    # --- логіка ---
    def list_text(i, b):
        return f"P{i // 6 + 1}  {b.get('label', '?')}"

    def refresh_list(select=None):
        listbox.delete(0, "end")
        for i, b in enumerate(cfg["buttons"]):
            listbox.insert("end", list_text(i, b))
        if select is not None and 0 <= select < len(cfg["buttons"]):
            listbox.selection_clear(0, "end")
            listbox.selection_set(select)
            listbox.see(select)

    def paint_theme():
        for btn, key in ((btn_a1, "accent"), (btn_a2, "accent2")):
            c = cfg["theme"].get(key, "#FFFFFF")
            btn.configure(bg=c, activebackground=c, fg=_fg_for(c))

    def set_color_button():
        c = v_color.get()
        btn_color.configure(bg=c, activebackground=c, fg=_fg_for(c))

    def update_preview():
        c = v_color.get()
        preview.delete("all")
        preview.create_rectangle(2, 2, 108, 108, fill="#141826", outline=c)
        if v_shape.get() == "square":
            preview.create_rectangle(30, 14, 80, 64, fill=c, outline="")
        else:
            preview.create_oval(30, 14, 80, 64, fill=c, outline="")
        preview.create_text(55, 39, text=(v_glyph.get() or "?")[:1].upper(),
                            font=("Segoe UI", 22, "bold"), fill="#080A12")
        preview.create_text(55, 88, text=v_label.get().upper()[:12],
                            font=("Segoe UI", 9, "bold"), fill="#EBEEF8")

    def on_type_change(*_):
        kind = TYPES.get(v_type.get(), "program")
        if kind == "system":
            e_target.grid_remove()
            combo_system.grid(row=5, column=1, columnspan=2, sticky="w", **pad)
            browse_btn.state(["disabled"])
            e_args.state(["disabled"])
            if v_target.get() not in SYSTEM_ACTIONS:
                v_target.set(next(iter(SYSTEM_ACTIONS)))
        else:
            combo_system.grid_remove()
            e_target.grid(row=5, column=1, columnspan=2, sticky="w", **pad)
            if kind == "program":
                browse_btn.state(["!disabled"])
                e_args.state(["!disabled"])
            else:
                browse_btn.state(["disabled"])
                e_args.state(["disabled"])

    def on_form_change(*_):
        if len(v_glyph.get()) > 1:
            v_glyph.set(v_glyph.get()[:1])
            return
        if loading[0] or sel[0] is None:
            return
        i = sel[0]
        b = cfg["buttons"][i]
        b["label"] = v_label.get()
        b["glyph"] = v_glyph.get()
        b["color"] = v_color.get()
        b["shape"] = v_shape.get()
        b["type"] = TYPES.get(v_type.get(), "program")
        b["target"] = v_target.get()
        b["args"] = v_args.get()
        dirty[0] = True
        status.set("Unsaved changes")
        listbox.delete(i)
        listbox.insert(i, list_text(i, b))
        listbox.selection_set(i)
        update_preview()

    def on_type_var(*_):
        on_type_change()
        on_form_change()

    def load_form(i):
        b = cfg["buttons"][i]
        loading[0] = True
        v_label.set(b.get("label", ""))
        v_glyph.set(b.get("glyph", ""))
        v_color.set(b.get("color", "#00E5FF"))
        v_shape.set(b.get("shape", "circle"))
        v_type.set(TYPE_NAMES.get(b.get("type", "program"), TYPE_NAMES["program"]))
        v_target.set(b.get("target", ""))
        v_args.set(b.get("args", ""))
        loading[0] = False
        on_type_change()
        set_color_button()
        update_preview()

    def clear_form():
        loading[0] = True
        for v in (v_label, v_glyph, v_target, v_args):
            v.set("")
        loading[0] = False
        update_preview()

    def on_select(_event=None):
        idx = listbox.curselection()
        if idx:
            sel[0] = idx[0]
            load_form(sel[0])

    def new_button():
        if len(cfg["buttons"]) >= MAX_BUTTONS:
            messagebox.showinfo("Limit reached", f"The deck holds up to {MAX_BUTTONS} buttons.")
            return
        cfg["buttons"].append({"id": next_id(cfg), "label": "NEW", "glyph": "N",
                               "color": "#00E676", "shape": "circle",
                               "type": "program", "target": "", "args": ""})
        dirty[0] = True
        sel[0] = len(cfg["buttons"]) - 1
        refresh_list(sel[0])
        load_form(sel[0])
        e_label.focus_set()
        e_label.selection_range(0, "end")

    def delete_button():
        if sel[0] is None:
            return
        if not messagebox.askyesno("Delete", "Delete this button?"):
            return
        del cfg["buttons"][sel[0]]
        dirty[0] = True
        n = len(cfg["buttons"])
        if n:
            sel[0] = min(sel[0], n - 1)
            refresh_list(sel[0])
            load_form(sel[0])
        else:
            sel[0] = None
            refresh_list()
            clear_form()

    def move(d):
        i = sel[0]
        if i is None:
            return
        j = i + d
        bs = cfg["buttons"]
        if not 0 <= j < len(bs):
            return
        bs[i], bs[j] = bs[j], bs[i]
        sel[0] = j
        dirty[0] = True
        refresh_list(j)

    def pick_color():
        c = colorchooser.askcolor(color=v_color.get(), title="Icon color")[1]
        if c:
            v_color.set(c)
            set_color_button()

    def pick_theme(key):
        c = colorchooser.askcolor(color=cfg["theme"].get(key, "#FFFFFF"), title="Theme color")[1]
        if c:
            cfg["theme"][key] = c
            dirty[0] = True
            status.set("Unsaved changes")
            paint_theme()

    def set_theme(a, b):
        cfg["theme"]["accent"], cfg["theme"]["accent2"] = a, b
        dirty[0] = True
        status.set("Unsaved changes")
        paint_theme()

    def browse():
        types = ([("Programs", "*.exe *.lnk *.bat *.cmd"), ("All files", "*.*")]
                 if IS_WIN else [("All files", "*")])
        path = filedialog.askopenfilename(title="Choose a program", filetypes=types)
        if path:
            v_target.set(os.path.normpath(path))
            if not v_label.get() or v_label.get() == "NEW":
                name = os.path.splitext(os.path.basename(path))[0]
                v_label.set(name.upper()[:12])
                v_glyph.set(name[:1].upper())

    def save():
        save_config(cfg)
        dirty[0] = False
        status.set("Saved - the deck updates in a second")

    def on_close():
        if dirty[0]:
            answer = messagebox.askyesnocancel("Unsaved changes", "Save before closing?")
            if answer is None:
                return
            if answer:
                save()
        root.destroy()

    def on_extra_change(*_):
        cfg["chat"]["enabled"] = bool(v_chat_on.get())
        cfg["chat"]["channel"] = v_chat_ch.get().strip().lstrip("#")
        try:
            cfg["idle_clock_sec"] = max(0, int(v_idle.get()))
        except ValueError:
            return
        dirty[0] = True
        status.set("Unsaved changes")

    for var in (v_chat_on, v_chat_ch, v_idle):
        var.trace_add("write", on_extra_change)
    for var in (v_label, v_glyph, v_color, v_shape, v_target, v_args):
        var.trace_add("write", on_form_change)
    v_type.trace_add("write", on_type_var)
    listbox.bind("<<ListboxSelect>>", on_select)
    root.protocol("WM_DELETE_WINDOW", on_close)

    paint_theme()
    if cfg["buttons"]:
        sel[0] = 0
        refresh_list(0)
        load_form(0)
    on_type_change()
    root.mainloop()


# ---------- Читання команд від ESP32 ----------
def reader(ser, layout_request):
    while True:
        try:
            line = ser.readline().decode("utf-8", errors="ignore").strip()
        except (serial.SerialException, OSError):
            return
        try:
            if line.startswith("BTN:"):
                press(int(line[4:]))
            elif line.startswith("MEDIA:"):
                media_command(line[6:])
            elif line == "CMD:ADD":
                launch_manager()
            elif line == "REQ:LAYOUT":
                layout_request.set()
            elif line.startswith("BOOT:"):
                code = int(line[5:])
                log(f"ESP32 запустилась, причина: {BOOT_REASONS.get(code, code)}")
            elif line.startswith("DBG:"):
                log("ESP32 " + line[4:], console=False)       # лише у файл deck.log
        except Exception:
            log("Помилка обробки команди від ESP32:\n" + traceback.format_exc())


# ---------- Основний цикл ----------
_last_err = {}


def guarded(label, fn, *args):
    """Збій однієї частини (температура, FPS, медіа...) не повинен ні зупиняти скрипт, ні рвати порт."""
    try:
        return fn(*args)
    except PortLost:
        raise
    except Exception:
        now = time.time()
        if now - _last_err.get(label, 0) > 60:                # не частіше раза на хвилину
            _last_err[label] = now
            log(f"Помилка в '{label}':\n{traceback.format_exc()}")
        return None


def run_session(ser):
    fps_mon = FpsMonitor()
    chat = ChatClient()
    layout_request = threading.Event()
    t = threading.Thread(target=reader, args=(ser, layout_request), daemon=True)
    t.start()
    psutil.cpu_percent(None)
    state = {"mtime": None}
    layout_request.set()                       # надіслати кнопки одразу після підключення

    def sync_layout():
        mtime = os.path.getmtime(CONFIG_PATH) if os.path.exists(CONFIG_PATH) else None
        if layout_request.is_set() or mtime != state["mtime"]:
            layout_request.clear()
            cfg = load_config()
            state["mtime"] = os.path.getmtime(CONFIG_PATH)
            chat.configure(cfg["chat"].get("enabled"), cfg["chat"].get("channel", ""))
            send_layout(ser, cfg)

    def send_stats():
        cpu = int(psutil.cpu_percent(None))
        ram = int(psutil.virtual_memory().percent)
        temp = guarded("temp", get_temp)
        temp_str = str(temp) if temp is not None else "--"
        w(ser, f"S|{cpu}|{temp_str}|{ram}|{fps_mon.fps}\n")

    def send_clock():
        now = datetime.now()
        date = clean(now.strftime("%a %d %b %Y"), 20)
        w(ser, f"C|{now.hour}|{now.minute}|{now.second}|{date}\n")
        w(ser, f"Y|{chat.mode}|{clean(chat.channel, 25)}\n")

    def send_media():
        state_, title, artist, pct = guarded("media", read_media) or (-1, "", "", 0)
        w(ser, f"M|{state_}|{title}|{artist}|{pct}\n")

    tick = 0
    try:
        while t.is_alive():
            if tick % 4 == 0:                  # раз на секунду
                guarded("layout", sync_layout)
                guarded("fps", fps_mon.update)
                guarded("stats", send_stats)
                guarded("clock", send_clock)
                guarded("media", send_media)
            guarded("chat", flush_chat, ser, chat)   # чат перевіряємо 4 рази на секунду
            tick += 1
            time.sleep(0.25)
    finally:
        chat.stop()
        fps_mon.close()


def main():
    load_config()                              # створить deck_config.json, якщо його ще немає
    last_msg = None

    def say(msg):                              # не спамимо однаковими повідомленнями
        nonlocal last_msg
        if msg != last_msg:
            log(msg)
            last_msg = msg

    while True:
        port = find_port()
        if port is None:
            say("ESP32 не знайдено: підключи USB або вкажи PORT вручну")
            time.sleep(2)
            continue
        try:
            ser = open_port(port)
        except (serial.SerialException, OSError) as e:
            say(f"Не вдалося відкрити {port}: {e}")
            time.sleep(2)
            continue
        try:
            with ser:
                say(f"Підключено до {port}")
                run_session(ser)
                say("Порт закрився: плата відключилась або перезавантажилась")
        except PortLost as e:
            say(f"Зв'язок із портом втрачено: {e}")
        except Exception:
            log("Неочікувана помилка:\n" + traceback.format_exc())
        time.sleep(2)


if __name__ == "__main__":
    if "--manager" in sys.argv:
        run_manager()
    else:
        main()
