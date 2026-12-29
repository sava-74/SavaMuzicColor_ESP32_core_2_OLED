"""Отклик восьми полос на тоны одинакового цифрового уровня."""
from array import array
from math import cos, pi, sin
from pathlib import Path
from statistics import median
import re
import sys
import wave

HZ = (125, 250, 500, 1000, 2000, 4000, 8000, 10000)
ORDER = HZ + HZ[::-1]
RATE = 48000


def generate():
    folder = Path(__file__).resolve().parent / "logs"
    folder.mkdir(exist_ok=True)
    audio = array("h", [0]) * (37 * RATE)

    def tone(start, freq, count):
        # Плавные края по 20 мс. Пиковый уровень совпадает с опытом на импульсах.
        for i in range(count):
            ramp = min(i, count-1-i, 960) / 960
            audio[start*RATE+i] = round(4000*(1-cos(pi*ramp))*sin(2*pi*freq*i/RATE))

    tone(2, 1000, RATE//2)
    for i, freq in enumerate(ORDER):
        tone(4+2*i, freq, RATE)
    if sys.byteorder != "little":
        audio.byteswap()
    with wave.open(str(folder / "bands.wav"), "wb") as w:
        w.setparams((1, 2, RATE, 0, "NONE", "NONE"))
        w.writeframes(audio.tobytes())


def analyze(path):
    frames = []
    prev = None
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        match = re.fullmatch(r"P([0-9A-F]{8}) 128 ([0-9A-F]{16})", line)
        if not match:
            raise ValueError(f"Ошибка записи {line[:64]}")
        seq = int(match[1], 16)
        if prev is not None and (seq-prev) % 2**32 != 1:
            raise ValueError("Разрыв потока DMA или COM")
        prev = seq
        frames.append([-v/2 for v in bytes.fromhex(match[2])])
    if len(frames) < 9100:
        raise ValueError("Неполная запись")
    # Синхронизация по маркеру в четвёртой полосе. В расчёт берём середину тонов.
    threshold = median(f[3] for f in frames[:400]) + 10
    start = next((i for i in range(430, 850)
                  if all(f[3] > threshold for f in frames[i:i+90])), None)
    if start is None or start + 8500 > len(frames):
        raise ValueError("Проверьте маркер и длительность записи")
    quiet = frames[:400]
    rows = []
    for i in range(16):
        k = start + 500*(i+1)
        rows.append(list(map(median, zip(*frames[k+50:k+200]))))
        quiet.extend(frames[k+350:k+475])
    noise = list(map(median, zip(*quiet)))
    output = [f"Кадров {len(frames)}, маркер {start*4} мс. Медианы в dBFS.",
              "     Гц    К1    К2    К3    К4    К5    К6    К7    К8"]
    for title, row in [("Фон", noise), *zip(ORDER, rows)]:
        output.append(f"{title:7}" + "".join(f"{v:6.1f}" for v in row))
    report = "\n".join(output)
    path.with_suffix(".txt").write_text(report, encoding="utf-8-sig")
    print(report)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        analyze(Path(sys.argv[1]))
    else:
        generate()
