"""Тестовые импульсы и подсчёт откликов SavaFFTBench. Только стандартный Python."""
from array import array
from math import sin, pi
from pathlib import Path
import re
from statistics import median
import sys
import wave

RATE = 48000
LENGTHS = (100, 50, 25, 10, 5, 2)
# 251 мс смещает импульс относительно сетки FFT с шагом 4 мс.
STEP = 251
REPEATS = 20
GROUP = REPEATS * STEP + 500
ROOT = Path(__file__).resolve().parent


def generate(path):
    # Маркер 1 кГц длится 500 мс. Первая серия начинается через секунду от его начала.
    audio = array("h", [0]) * ((3000 + GROUP * len(LENGTHS)) * 48)

    def tone(start, duration):
        # Короткий плавный фронт по 0,25 мс с каждой стороны уменьшает щелчки.
        for i in range(duration * 48):
            gain = min(1, i / 12, (duration * 48 - i) / 12)
            audio[start * 48 + i] = round(8000 * gain * sin(2 * pi * i / 48))

    tone(1000, 500)
    for group, ms in enumerate(LENGTHS):
        for i in range(REPEATS):
            tone(2000 + group * GROUP + i * STEP, ms)
    if sys.byteorder != "little":
        audio.byteswap()
    with wave.open(str(path), "wb") as out:
        out.setparams((1, 2, RATE, 0, "NONE", "NONE"))
        out.writeframes(audio.tobytes())


def analyze(path):
    # Канал 4 включает 1 кГц. Время восстанавливаем из счётчика DMA, а не времени USB.
    frames = []
    previous = None
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if line.startswith(("INVALID", "STOP")):
            raise ValueError(line)
        m = re.fullmatch(r"P([0-9A-F]{8}) 128 ([0-9A-F]{16})", line.strip())
        if not m:
            continue
        seq = int(m[1], 16)
        if previous is not None and (seq - previous) % 2**32 != 1:
            raise ValueError("Разрыв потока. Повторите запись.")
        previous = seq
        frames.append(-bytes.fromhex(m[2])[3] / 2)
    if len(frames) < 8500:
        raise ValueError("Недостаточно данных. Проверьте PULSE_TEST=1 и шаг 128.")
    noise = median(frames[:200])
    # Ищем длинный опорный сигнал по устойчивому превышению фона.
    threshold = noise + 10
    start = next((i for i in range(200, len(frames)-100)
                  if frames[i] >= threshold and min(frames[i:i+100]) >= threshold), None)
    if start is None:
        raise ValueError("Нет устойчивого маркера 1 кГц. Проверьте фон и громкость.")
    result = [f"Фон {noise} dBFS, порог {threshold} dBFS, шаг 4 мс.",
              "Длина | откликов | превышений в паузах | медиана пика"]
    for group, ms in enumerate(LENGTHS):
        peaks, quiet = [], []
        for i in range(REPEATS):
            k = start + round((1000 + GROUP*group + i*STEP)/4)
            if k + 55 > len(frames):
                raise ValueError("Запись оборвалась до конца теста.")
            peaks.append(max(frames[k-5:k+32]))
            quiet.append(max(frames[k+40:k+55]))
        hits = sum(v >= threshold for v in peaks)
        false = sum(v >= threshold for v in quiet)
        result.append(f"{ms:3} мс | {hits:2}/20 | {false:2}/20 | {median(peaks):.2f} dBFS")
    return "\n".join(result)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        print(analyze(Path(sys.argv[1])))
    else:
        folder = ROOT / "logs"
        folder.mkdir(exist_ok=True)
        generate(folder / "pulses.wav")
