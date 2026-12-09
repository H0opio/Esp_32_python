import time
import psutil
import serial

PORT = "COM3"  # <-- Поставь свой COM-порт!
BAUD = 115200

ser = serial.Serial(PORT, BAUD, timeout=1)
time.sleep(2)

print("Дашборд запущен! Нажми Ctrl+C для выхода.")

while True:
    cpu = int(psutil.cpu_percent(interval=1))
    ram = int(psutil.virtual_memory().percent)
    
    temp = "--"
    if hasattr(psutil, "sensors_temperatures"):
        temps = psutil.sensors_temperatures()
        if temps:
            for name in ("coretemp", "k10temp", "acpitz"):
                if name in temps and temps[name]:
                    temp = int(temps[name][0].current)
                    break

    msg = f"CPU:{cpu}|TEMP:{temp}|RAM:{ram}\n"
    ser.write(msg.encode("utf-8"))
