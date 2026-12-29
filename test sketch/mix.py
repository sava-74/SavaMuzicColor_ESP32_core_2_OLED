"""Смеси тонов и сравнение импульсов с басом и без него. Только стандартный Python."""
from array import array
from math import cos, pi, sin
from pathlib import Path
from statistics import median
import re
import sys
import wave

HZ = (125, 250, 500, 1000, 2000, 4000, 8000, 10000)
TESTS = [(f,) for f in HZ] + [(250, 1000), (250, 8000), (500, 2000, 8000),
                               (250, 1000, 4000, 10000), HZ]
RATE = 48000


def generate():
    data = array("h", [0]) * (37 * RATE)

    def tone(ms, duration, freq, level, ramp=20):
        # Одинаковая амплитуда компонента во всех смесях, без нормировки по пику.
        for i in range(duration * 48):
            edge = min(i, duration*48-1-i, ramp*48) / (ramp*48)
            data[ms*48+i] += round(level*(1-cos(pi*edge))/2*sin(2*pi*freq*i/RATE))

    tone(2000, 500, 1000, 8000)
    for i, group in enumerate(TESTS):
        for f in group:
            tone(4000+1500*i, 900, f, 2000)
    for base in (24000, 30000):
        if base == 30000:
            tone(base, 5800, 250, 6000)
        for i in range(20):
            tone(base+500+251*i, 10, 8000, 1000, 1)
    if sys.byteorder != "little":
        data.byteswap()
    folder = Path(__file__).resolve().parent / "logs"
    folder.mkdir(exist_ok=True)
    with wave.open(str(folder / "mix.wav"), "wb") as w:
        w.setparams((1, 2, RATE, 0, "NONE", "NONE"))
        w.writeframes(data.tobytes())


def analyze(path):
    frames = []
    prev = None
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        m = re.fullmatch(r"P([0-9A-F]{8}) 128 ([0-9A-F]{16})", line)
        if not m:
            raise ValueError(f"Ошибка записи {line[:64]}")
        seq = int(m[1], 16)
        if prev is not None and (seq-prev) % 2**32 != 1:
            raise ValueError("Разрыв потока")
        prev = seq
        frames.append([-v/2 for v in bytes.fromhex(m[2])])
    if len(frames) < 9100:
        raise ValueError("Неполная запись")
    background = list(map(median, zip(*frames[:400])))
    marker = next((i for i in range(430, 850)
                   if all(f[3] > background[3]+10 for f in frames[i:i+90])), None)
    if marker is None or marker+8500 > len(frames):
        raise ValueError("Не найден маркер или конец записи")
    output = [f"Кадров {len(frames)}, маркер {marker*4} мс. Уровни в dBFS.",
              "Каналы      К1    К2    К3    К4    К5    К6    К7    К8"]
    output.append("Фон     " + "".join(f"{v:6.1f}" for v in background))
    for i, group in enumerate(TESTS):
        k = marker + 500 + i*375
        row = list(map(median, zip(*frames[k+50:k+175])))
        label = "".join(str(HZ.index(f)+1) for f in group)
        output.append(f"{label:8}" + "".join(f"{v:6.1f}" for v in row))
    # К7, один порог в обеих сериях. Проверяем паузу после каждого импульса.
    threshold = background[6]+10
    for offset in (5500, 7000):
        peaks, pauses = [], []
        for i in range(20):
            k = marker + offset + 125 + round(251*i/4)
            peaks.append(max(f[6] for f in frames[k-6:k+14]))
            pauses.append(max(f[6] for f in frames[k+24:k+44]))
        output.append(("Без баса" if offset == 5500 else "С басом") +
                      f" порог {threshold}, отклики {sum(v >= threshold for v in peaks)}/20,"
                      f" паузы {sum(v >= threshold for v in pauses)}/20,"
                      f" пики min/med/max {min(peaks)}/{median(peaks)}/{max(peaks)},"
                      f" максимум пауз {max(pauses)}")
    report = "\n".join(output)
    path.with_suffix(".txt").write_text(report, encoding="utf-8-sig")
    print(report)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        analyze(Path(sys.argv[1]))
    else:
        generate()
