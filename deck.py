import asyncio
import os
import subprocess
import threading
import time
from collections import deque

import psutil
import serial

try:
    from unidecode import unidecode
except ImportError:
    unidecode = None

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
PORT = "COM3"
BAUD = 115200

BRAVE = r"C:\Program Files\BraveSoftware\Brave-Browser\Application\brave.exe"
PRESENTMON = r"D:\tools\PresentMon-2.6.1-x64.exe"       # шлях до PresentMon
GAME_PROCESSES = {"deadlock.exe"}             # процеси ігор (Deadlock), малими літерами
MEDIA_APP_HINT = "brave"                      # "" = брати будь-який медіа-сеанс

ACTIONS = {
    0: f'start "" "{BRAVE}"',
    1: 'code',
    2: r'start "" "%LOCALAPPDATA%\Discord\Update.exe" --processStart Discord.exe',
    3: 'start steam:',
    4: 'start wt',
    5: 'start taskmgr',
    6: 'start steam://rungameid/1422450',                  # Deadlock
    7: f'start "" "{BRAVE}" --app=https://music.youtube.com',  # YouTube Music
}
# ==================================================


def run_action(button: int) -> None:
    command = ACTIONS.get(button)
    if command is None:
        print(f"Кнопка {button} не налаштована")
        return
    print(f"Кнопка {button} -> {command}")
    subprocess.Popen(command, shell=True)


# ---------- Температура (потрібен запущений LibreHardwareMonitor) ----------
def get_temp():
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


# ---------- FPS через PresentMon ----------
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
        game = self._find_game()

        if self._proc and self._proc.poll() is not None:
            self._proc = None                      # PresentMon сам завершився

        if game and self._proc is None and time.time() > self._next_try \
                and os.path.exists(PRESENTMON):
            self._next_try = time.time() + 10      # не частіше ніж раз на 10 с
            self._start(game)
        elif not game and self._proc:
            self.close()

    def _start(self, game):
        self._frames.clear()
        self._proc = subprocess.Popen(
            [PRESENTMON, "--process_name", game, "--output_stdout",
             "--no_console_stats", "--stop_existing_session"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
            creationflags=subprocess.CREATE_NO_WINDOW)
        threading.Thread(target=self._read, args=(self._proc,), daemon=True).start()

    def _read(self, proc):
        col = None
        for line in proc.stdout:
            parts = line.strip().split(",")
            if col is None:                        # перший рядок = заголовок CSV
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


# ---------- Медіа (YouTube Music) ----------
def clean(text: str, n: int = 24) -> str:
    if unidecode:
        text = unidecode(text)                     # кирилицю -> латиниця
    else:
        text = text.encode("ascii", "ignore").decode()
    return text.replace("|", " ").replace("\n", " ")[:n]


async def _get_session():
    manager = await MediaManager.request_async()
    for s in manager.get_sessions():
        if MEDIA_APP_HINT in s.source_app_user_model_id.lower():
            return s
    return None


async def _read_media():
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


def read_media():
    if MediaManager is None:
        return -1, "", "", 0
    try:
        return asyncio.run(_read_media())
    except Exception:
        return -1, "", "", 0


async def _media_command(cmd: str):
    session = await _get_session()
    if session is None:
        return
    if cmd == "PLAY":
        await session.try_toggle_play_pause_async()
    elif cmd == "NEXT":
        await session.try_skip_next_async()
    elif cmd == "PREV":
        await session.try_skip_previous_async()


def media_command(cmd: str):
    if MediaManager is None:
        return
    try:
        asyncio.run(_media_command(cmd))
    except Exception as e:
        print("Помилка медіа-команди:", e)


# ---------- Читання команд від ESP32 ----------
def reader(ser: serial.Serial):
    while True:
        try:
            line = ser.readline().decode("utf-8", errors="ignore").strip()
        except (serial.SerialException, OSError):
            return                                  # порт зник — завершуємо потік
        if line.startswith("BTN:"):
            try:
                run_action(int(line[4:]))
            except ValueError:
                pass
        elif line.startswith("MEDIA:"):
            media_command(line[6:])


# ---------- Основний цикл ----------
def run_session(ser: serial.Serial):
    fps_mon = FpsMonitor()
    t = threading.Thread(target=reader, args=(ser,), daemon=True)
    t.start()
    psutil.cpu_percent(None)                        # перший виклик "прогріває" лічильник
    try:
        while t.is_alive():
            fps_mon.update()
            cpu = int(psutil.cpu_percent(None))
            ram = int(psutil.virtual_memory().percent)
            temp = get_temp()
            temp_str = str(temp) if temp is not None else "--"
            ser.write(f"S|{cpu}|{temp_str}|{ram}|{fps_mon.fps}\n".encode())

            state, title, artist, pct = read_media()
            ser.write(f"M|{state}|{title}|{artist}|{pct}\n".encode())
            time.sleep(1)
    finally:
        fps_mon.close()


def main():
    while True:
        try:
            with serial.Serial(PORT, BAUD, timeout=1) as ser:
                print(f"Підключено до {PORT}")
                run_session(ser)
        except (serial.SerialException, OSError):
            pass
        print("Немає зв'язку, пробую знову...")
        time.sleep(2)


if __name__ == "__main__":
    main()