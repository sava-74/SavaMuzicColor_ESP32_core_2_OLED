"""Запись SavaFFT8 в текстовый файл. Python 3 и pyserial, без отправки команд."""
import argparse
from datetime import datetime
from pathlib import Path
import time

import serial
from export_scope import export_scope


def record(port, seconds):
    # Не подаём сигналы управления загрузчиком и не пишем в UART.
    device = serial.Serial(port=None, baudrate=115200, timeout=0.5)
    device.dtr = device.rts = False
    device.port = port
    directory = Path(__file__).resolve().parent / "logs"
    directory.mkdir(exist_ok=True)
    filename = directory / f"SavaFFT8_{datetime.now():%Y-%m-%d_%H-%M-%S_%f}.log"
    with device, filename.open("x", encoding="utf-8", buffering=1) as log:
        print(f"{port}, 115200. Файл: {filename}\nОстановка: Ctrl+C", flush=True)
        start = time.monotonic()
        pending = bytearray()
        count = waves = 0
        try:
            while not seconds or time.monotonic() - start < seconds:
                # Сохраняем неполную строку при тайм-ауте до получения перевода строки.
                pending.extend(device.read_until(size=1024))
                if not pending or (not pending.endswith(b"\n") and len(pending) < 4096):
                    continue
                line = pending.decode("utf-8", errors="replace").strip()
                pending.clear()
                if not line:
                    continue
                stamp = datetime.now().isoformat(timespec="milliseconds")
                log.write(f"{stamp} {line}\n")
                # Сохраняем полную форму сигнала в журнал, в консоли оставляем только сводку.
                if line.startswith("WAVE "):
                    waves += 1
                else:
                    print(line, flush=True)
                count += line.startswith("Fs=")
        except KeyboardInterrupt:
            pass
        print(f"Строк SavaFFT8: {count}, снимков: {waves}. Сохранено: {filename}")
    # Сначала освобождаем COM и закрываем журнал, затем создаём автономную копию.
    if count:
        try:
            print(f"Открыть в браузере: {export_scope(filename)}")
        except (OSError, ValueError) as exc:
            print(f"Журнал сохранён. HTML не создан: {exc}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM8")
    parser.add_argument("--seconds", type=float, default=0, help="Длительность, 0 — до Ctrl+C")
    args = parser.parse_args()
    try:
        record(args.port, args.seconds)
    except serial.SerialException as exc:
        print(f"Ошибка {args.port}. Проверьте подключение и закройте монитор порта и плоттер Arduino IDE.\n{exc}")
        raise SystemExit(1)
