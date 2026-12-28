"""Контрольные сигналы для восьми полос скетча 2f42598. Python 3, без зависимостей."""
from math import cos, sin, pi, log10, sqrt

N = 256
ENDS = (3, 5, 8, 14, 24, 42, 73, 127)


def spectrum(freq, rate, amplitude, legacy=False, phase=0, harmonic=0, swap=False):
    # Идеальный 12-битный АЦП. Задаём пиковое отклонение от середины шкалы в кодах.
    # Вторая гармоника задаётся долей от основной амплитуды до выборки.
    angles = [2 * pi * freq * i / rate + phase for i in range(N)]
    raw = [round(2048 + amplitude * (sin(t) + harmonic * sin(2*t))) for t in angles]
    if swap:
        # Имитация ошибки порядка соседних слов старого драйвера I2S.
        raw[::2], raw[1::2] = raw[1::2], raw[::2]
    mean = sum(raw) / N
    # В опыте I2S использовалось окно Ханна, в текущем скетче — Хэмминга.
    a = 0.5 if legacy else 0.54
    data = [(x - mean) * (a - (1 - a) * cos(2 * pi * i / (N - 1)))
            for i, x in enumerate(raw)]
    # Прямое ДПФ как независимая проверка FFT. Для вещественного входа с нулевой
    # мнимой частью dsps_cplx2reC_fc32 удваивает интересующие нас коэффициенты.
    result = []
    # Последнее значение (Найквист) показываем отдельно, в восемь полос оно не входит.
    for k in range(N // 2 + 1):
        w = 2 * pi * k / N
        scale = 1 if legacy else 2
        result.append(scale * sum(x * complex(cos(w*i), -sin(w*i)) for i, x in enumerate(data)))
    return result


def bands(values):
    # Берём максимум в каждой полосе до порогов, сглаживания и общего фильтра.
    return [max(values[a + 1:b + 1]) for a, b in zip((1,) + ENDS, ENDS)]


if __name__ == "__main__":
    # Архив v1_9_I2S_WIFI. Показываем пики до коэффициентов и отрисовки.
    old = list(map(abs, spectrum(2000, 10000, 200, legacy=True)))
    edges = (2, 5, 8, 15, 25, 46, 71, 102, 127)
    old_peaks = [max(old[a + 1:b + 1]) for a, b in zip(edges, edges[1:])]
    print("I2S/Hann", [round(x, 2) for x in old_peaks], "выше 3.1:", sum(x >= 3.1 for x in old_peaks))
    for rate, freq in [(24400, 2000), (25000, 2000), (25000, 2400), (25000, 300)]:
        peaks = bands(list(map(abs, spectrum(freq, rate, 200))))
        ratio = sorted(peaks)[-2] / max(peaks)
        print(rate, freq, list(map(round, peaks)), f"{20 * log10(ratio):.1f} дБ")

    # Изолируем только переполнение суммы квадратов. Отрицательные компоненты
    # сначала переводим в знаковые целые. Прямое преобразование отрицательного
    # float в uint32_t вне диапазона в C++ не имеет гарантированного результата.
    for amplitude in (200, 500, 700, 1000):
        z = spectrum(2000, 25000, amplitude)[20]
        power = int(z.real)**2 + int(z.imag)**2
        print(amplitude, round(abs(z)), round(sqrt(power % (2**32))))

    # Печатаем частоту сильнейшего бина, включая контрольный бин 128.
    # Значения на границе Найквиста даны в масштабе модели, до упаковки ESP-DSP.
    print("Fs, тон, условия, максимум (Гц), пики каналов 1–8")
    for rate, freq, options in [
        (20000, 2000, {}), (20000, 6000, {}), (20000, 8000, {}),
        (20000, 9850, {}), (20000, 9850, {"harmonic": 0.1}),
        (20000, 10000, {}), (20000, 10000, {"phase": pi/2}),
        (20000, 9700, {"swap": True}), (16000, 10000, {}),
        (20300, 10000, {"harmonic": 0.1}),
        (32000, 10000, {}), (32000, 10000, {"swap": True}),
        (24400, 10000, {}), (48000, 10000, {}),
    ]:
        mag = list(map(abs, spectrum(freq, rate, 200, **options)))
        peak = max(range(1, len(mag)), key=mag.__getitem__)
        print(rate, freq, options, peak * rate / N if mag[peak] else "—",
              [round(x) for x in bands(mag)])

    # При строго равномерной выборке эти два тона различаются только знаком.
    for f, alias, fs in [(10000, 6000, 16000), (20000, 300, 20300)]:
        original = list(map(abs, spectrum(f, fs, 200)))
        folded = list(map(abs, spectrum(alias, fs, 200)))
        assert max(abs(x - y) for x, y in zip(original, folded)) < 1e-6
    # На частоте Найквиста результат зависит от фазы. После перестановки пар
    # при 32 кГц образ 6 кГц (бин 48) превосходит исходные 10 кГц (бин 80).
    assert max(map(abs, spectrum(10000, 20000, 200))) == 0
    assert abs(spectrum(10000, 20000, 200, phase=pi/2)[128]) > 50000
    swapped = spectrum(10000, 32000, 200, swap=True)
    assert abs(swapped[48]) > abs(swapped[80])
