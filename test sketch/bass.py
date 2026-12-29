"""К1 и К2 при ступенчатом проходе 40–500 Гц. Обычная и двойная FFT."""
from array import array
from math import cos, sin, pi
from pathlib import Path
from statistics import median
import re
import sys
import wave

HZ = (40, 50, 60, 70, 80, 90, 100, 110, 120, 125, 130, 140, 150, 155, 160, 165,
      175, 187.5, 200, 220, 250, 280, 300, 312.5, 330, 340, 350, 375, 400, 450, 500, 125)


def generate():
    # 650 мс сигнала, 350 мс паузы. Повтор 125 Гц в конце проверяет дрейф.
    data = array("h", [0]) * (37 * 48000)
    for start, freq in [(2, 1000), *enumerate(HZ, 4)]:
        n = 24000 if start == 2 else 31200
        for i in range(n):
            fade = (1-cos(pi*min(i, n-1-i, 1440)/1440))/2
            data[start*48000+i] = round(8000*fade*sin(2*pi*freq*i/48000))
    if sys.byteorder != "little":
        data.byteswap()
    folder = Path(__file__).resolve().parent / "logs"
    folder.mkdir(exist_ok=True)
    with wave.open(str(folder / "bass.wav"), "wb") as w:
        w.setparams((1, 2, 48000, 0, "NONE", "NONE"))
        w.writeframes(data.tobytes())


def analyze(path):
    frames, times = [], []
    prev = mode = None
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        m = re.fullmatch(r"([PD])([0-9A-F]{8}) 128 ([0-9A-F]+)", line)
        if not m or len(m[3]) != (26 if m[1] == 'D' else 16):
            raise ValueError(f"Ошибка записи {line[:64]}")
        seq = int(m[2], 16)
        if prev is not None and (mode != m[1] or (seq-prev) % 2**32 != 1):
            raise ValueError("Разрыв потока")
        prev, mode = seq, m[1]
        frames.append([-v/2 for v in bytes.fromhex(m[3][:22])])
        if mode == 'D':
            times.append(int(m[3][22:], 16))
    marker = next((i for i in range(430, 850) if len(frames) >= 9100
                   and all(f[3] > -30 for f in frames[i:i+90])), None)
    if marker is None or marker+8500 > len(frames):
        raise ValueError("Не найден маркер или конец записи")
    output = [f"Кадров {len(frames)}, маркер {marker*4} мс. Медианы в dBFS."]
    if times:
        output.append(f"DMA до результата, мкс: медиана {median(times)}, максимум {max(times)}, свыше 4000: {sum(t>4000 for t in times)}")
    output.append("Гц       К1    К2    К3" + ("   НЧ1   НЧ2   НЧ3" if times else ""))
    def row(label, block):
        values = list(map(median, zip(*block)))
        output.append(f"{label:5}" + "".join(f"{v:6.1f}" for v in values[:3]+values[8:]))
    quiet = frames[:400]
    for i, freq in enumerate(HZ):
        k = marker + 500 + i*250
        row(str(freq), frames[k+50:k+140])
        quiet.extend(frames[k+205:k+240])
    row("Фон", quiet)
    report = "\n".join(output)
    path.with_suffix(".txt").write_text(report, encoding="utf-8-sig")
    print(report)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        analyze(Path(sys.argv[1]))
    else:
        generate()
