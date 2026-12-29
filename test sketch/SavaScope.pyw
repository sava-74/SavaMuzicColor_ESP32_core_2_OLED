"""Оконный осциллограф для SavaFFT8. Запуск двойным щелчком."""
from array import array
from datetime import datetime
from pathlib import Path
import math
import re
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk
from types import SimpleNamespace

import serial
from serial.tools import list_ports

LOGS = Path(__file__).resolve().parent / "logs"
BG, PANEL, WHITE, GREEN = "#091623", "#12293c", "#edf6ff", "#59efd0"


class History:
    def __init__(self):
        self.frames = []
        self.pending = None

    def feed(self, line):
        # Связываем строки по номеру блока и проверяем границы по сводке АЦП.
        prev, self.pending = self.pending, None
        wave = re.search(r"WAVE id=(\d+) data=([\da-fA-F]{1536})$", line)
        if wave and prev and wave[1] == prev.id:
            data = wave[2]
            x = array("H", (int(data[i:i+3], 16) for i in range(0, 1536, 3)))
            if (min(x), max(x)) == (prev.lo, prev.hi):
                prev.x = x
                return True
        m = re.search(r"Fs=(\d+) ADC=(\d+)\.\.(\d+) mean=([\d.]+) bin=\d+ Hz=([\d.]+) dBFS=([-\d.]+) bands= (.*?) mode=", line)
        if not m:
            return False
        try:
            fs, lo, hi = map(int, m.groups()[:3])
            mean, hz, db, *bands = map(float, [*m.groups()[3:6], *m[7].split()])
        except ValueError:
            return False
        if not (fs and 0 <= lo <= mean <= hi <= 4095 and len(bands) == 8
                and all(map(math.isfinite, [hz, db, *bands]))):
            return False
        stamp = re.search(r"\d\d:\d\d:\d\d(?:\.\d+)?", line)
        number = re.search(r" id=(\d+)", line)
        self.pending = SimpleNamespace(fs=fs, lo=lo, hi=hi, mean=mean, hz=hz,
            db=db, bands=bands, stamp=stamp[0] if stamp else "",
            id=number[1] if number else None, x=None)
        self.frames.append(self.pending)
        return True


class Scope:
    def __init__(self, root):
        self.root = root
        root.title("SavaFFT8   •   Осциллограф")
        root.geometry("1160x790")
        root.minsize(910, 610)
        root.configure(bg=BG)
        root.option_add("*Font", "{Segoe UI} 14")
        self.device = self.log = None
        self.history = History()
        self.index, self.live = 0, True
        top = tk.Frame(root, bg=BG)
        top.pack(fill="x", padx=12, pady=10)

        def button(parent, title, action, color=PANEL):
            b = tk.Button(parent, text=title, command=action, bg=color, fg=WHITE,
                          relief="flat", padx=12, cursor="hand2")
            b.pack(side="left", padx=4)
            return b

        self.port = ttk.Combobox(top, width=9, state="readonly", postcommand=self.refresh)
        self.port.pack(side="left", padx=6)
        self.refresh()
        self.connect = button(top, "Подключить", self.toggle, "#096953")
        button(top, "Открыть запись", self.load)
        self.status = tk.Label(top, text="Выберите порт и нажмите «Подключить»", bg=BG, fg=GREEN)
        self.status.pack(side="left", padx=8)
        # Ширина окна в отсчётах. Подписи пересчитываем по Fs текущего кадра.
        self.span = 512
        self.offset = 0
        sweep = tk.Frame(root, bg=BG)
        sweep.pack(fill="x", padx=16, pady=(0, 8))
        tk.Label(sweep, text="Развёртка, мс", fg=WHITE, bg=BG).pack(side="left")
        self.scales = {}
        for size in (16, 32, 64, 128, 256, 512):
            self.scales[size] = button(sweep, "", lambda n=size: self.zoom(n))
        tk.Label(sweep, text="Участок", fg=WHITE, bg=BG).pack(side="left", padx=8)
        self.pan = ttk.Scale(sweep, from_=0, to=1, command=self.move)
        self.pan.pack(side="left", fill="x", expand=True)
        bottom = tk.Frame(root, bg=BG)
        bottom.pack(side="bottom", fill="x", padx=12, pady=8)
        button(bottom, "◀ Назад", lambda: self.step(-1))
        self.pause = button(bottom, "Пауза", self.freeze)
        button(bottom, "Вперёд ▶", lambda: self.step(1))
        self.go = button(bottom, "В эфир", self.follow, "#11669b")
        self.position = tk.Label(bottom, bg=BG, fg=WHITE)
        self.position.pack(side="right")
        self.slider = ttk.Scale(root, from_=0, to=1, command=self.seek)
        self.slider.pack(side="bottom", fill="x", padx=22, pady=6)
        self.canvas = tk.Canvas(root, bg=PANEL, highlightthickness=0)
        self.canvas.pack(fill="both", expand=True, padx=16)
        self.canvas.bind("<Configure>", lambda e: self.draw())
        self.canvas.bind("<MouseWheel>", lambda e: self.zoom(
            max(16, self.span//2) if e.delta > 0 else min(512, self.span*2)))
        root.bind("<Left>", lambda e: self.step(-1))
        root.bind("<Right>", lambda e: self.step(1))
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.draw()
        root.after(40, self.poll)

    def refresh(self):
        names = [p.device for p in sorted(list_ports.comports())]
        self.port.configure(values=names)
        if self.port.get() not in names:
            self.port.set("COM8" if "COM8" in names else next(iter(names), ""))

    def stop(self):
        if self.device:
            self.device.close()
        if self.log:
            self.log.close()
        self.device = self.log = None
        self.port.configure(state="readonly")
        self.connect.configure(text="Подключить")
        self.status.configure(text="Порт свободен")
        self.live = False
        self.draw()

    def close(self):
        self.stop()
        self.root.destroy()

    def toggle(self):
        if self.device:
            return self.stop()
        if not self.port.get():
            return messagebox.showinfo("Нет порта", "Подключите плату и раскройте список портов.")
        try:
            # Только чтение. Не отправляем команд и не включаем управление загрузчиком.
            self.device = serial.Serial(None, 115200, timeout=0)
            self.device.dtr = self.device.rts = False
            self.device.port = self.port.get()
            self.device.open()
            LOGS.mkdir(exist_ok=True)
            self.log = (LOGS / f"SavaFFT8_{datetime.now():%Y-%m-%d_%H-%M-%S_%f}.log").open(
                "x", encoding="utf-8", buffering=1)
        except OSError as exc:
            self.stop()
            return messagebox.showerror("Нет подключения", f"Закройте монитор Arduino и проверьте порт и папку записи.\n{exc}")
        self.history, self.buffer = History(), b""
        self.last = time.monotonic()
        self.port.configure(state="disabled")
        self.connect.configure(text="Отключить")
        self.status.configure(text="Жду данные SCOPE 2…")
        self.follow()

    def poll(self):
        # Читаем только доступные байты, сохраняя хвост неполной строки до следующего опроса.
        try:
            if self.device:
                raw = self.device.read(min(self.device.in_waiting, 32768))
                lines = (self.buffer + raw).split(b"\n")
                self.buffer = lines.pop()[-4096:]
                changed = False
                for part in lines:
                    stamp = datetime.now().isoformat(timespec="milliseconds")
                    line = stamp + " " + part.decode(errors="replace").strip()
                    self.log.write(line + "\n")
                    changed |= self.history.feed(line)
                if changed:
                    self.last = time.monotonic()
                    self.status.configure(text=self.port.get() + "   ●   Идёт запись")
                    if self.live:
                        self.follow()
                    else:
                        self.timeline()
                elif time.monotonic() - self.last > 2:
                    self.status.configure(text="Нет данных SCOPE 2")
        except OSError as exc:
            self.stop()
            messagebox.showerror("Запись прервана", str(exc))
        finally:
            self.root.after(40, self.poll)

    def load(self):
        path = filedialog.askopenfilename(initialdir=LOGS, filetypes=[("Записи", "*.log *.txt")])
        if not path:
            return
        if self.device and not messagebox.askyesno("Открыть запись", "Завершить текущую запись и открыть сохранённую?"):
            return
        self.stop()
        history = History()
        try:
            with open(path, encoding="utf-8", errors="replace") as src:
                for line in src:
                    history.feed(line.strip())
        except OSError as exc:
            return messagebox.showerror("Ошибка чтения", str(exc))
        if not history.frames:
            return messagebox.showwarning("Пустая запись", "Измерения SavaFFT8 не найдены.")
        self.history = history
        self.status.configure(text="Архив • " + Path(path).stem[-22:])
        self.seek(0)

    def freeze(self):
        if not self.live:
            return self.follow()
        self.seek(self.index)

    def step(self, delta):
        self.seek(self.index + delta)
        return "break"

    def seek(self, value):
        self.live = False
        self.index = max(0, min(round(float(value)), len(self.history.frames)-1))
        self.draw()

    def follow(self):
        self.live = bool(self.device)
        frames = self.history.frames
        # Пока приходит длинная строка WAVE, удерживаем предыдущую кривую.
        self.index = max(0, len(frames)-1)
        if self.live and self.index and frames[-1].x is None and frames[-2].x is not None:
            self.index -= 1
        self.draw()

    def timeline(self):
        n = len(self.history.frames)
        self.slider.configure(to=max(1, n-1), value=self.index)
        self.position.configure(text=f"{self.index+1 if n else 0} / {n}")
        self.pause.configure(text="Пауза" if self.live else "Продолжить",
                             state="normal" if self.device else "disabled")
        self.go.configure(text="В эфир" if self.device else "В конец")

    def zoom(self, span):
        # Сохраняем середину выбранного участка при смене масштаба.
        self.offset = max(0, min(512-span, self.offset + (self.span-span)//2))
        self.span = span
        self.draw()

    def move(self, value):
        self.offset = max(0, min(512-self.span, round(float(value))))
        self.draw()

    def draw(self):
        self.timeline()
        fs = self.history.frames[self.index].fs if self.history.frames else 32000
        for size, b in self.scales.items():
            b.configure(text=f"{1000*size/fs:g}".replace(".", ","),
                        bg="#096953" if size == self.span else PANEL)
        self.pan.configure(to=max(1, 512-self.span), value=self.offset,
                           state="disabled" if self.span == 512 else "normal")
        c = self.canvas
        c.delete("all")
        w, h = c.winfo_width(), c.winfo_height()
        if w < 200:
            return

        def label(x, y, text, size=14, color=WHITE, anchor="center"):
            c.create_text(x, y, text=text, fill=color, anchor=anchor,
                          font=("Segoe UI", size, "bold"))

        if not self.history.frames:
            label(w/2, h/2, "Ожидание сигнала…" if self.device else
                  "Подключите плату или откройте запись", 22)
            return
        f = self.history.frames[self.index]
        tone = "Нет тона" if f.lo == f.hi else f"{f.hz:.1f} Гц"
        label(20, 33, tone, 26, GREEN, "w")
        label(w*.37, 33, f"{f.db:.1f} dBFS")
        label(w*.6, 33, f"АЦП  {f.lo}…{f.hi}")
        label(w-18, 33, f.stamp, 15, WHITE, "e")
        # Одинаковая вертикальная шкала для всех кадров, чтобы был виден спад уровня.
        left, right, top, base = 76, w-38, 72, int(h*.6)
        def y(v):
            return base - v*(base-top)/4095
        for v in (0, 1024, 2048, 3072, 4095):
            c.create_line(left, y(v), right, y(v), fill="#365064")
            label(left-8, y(v), v, 12, "#bed2e2", "e")
        for i in range(9):
            x = left + (right-left)*i/8
            c.create_line(x, top, x, base, fill="#365064")
            ms = 1000*(self.offset + self.span*i/8)/f.fs
            label(x, base+18, f"{ms:.4f}".rstrip("0").rstrip(".").replace(".", ","), 12)
        label(10, base+18, "мс", 12, WHITE, "w")
        if f.x is not None:
            c.create_line(left, y(f.mean), right, y(f.mean), fill="#ffd875", dash=(6, 5))
            # Включаем точку на правой границе, если она ещё внутри блока.
            samples = f.x[self.offset:self.offset+self.span+1]
            pts = [(left+i*(right-left)/self.span, y(v)) for i, v in enumerate(samples)]
            c.create_line(pts, fill=GREEN, width=2)
            for (x, yy), v in zip(pts, samples):
                if v <= 2 or v >= 4093:
                    c.create_oval(x-2, yy-2, x+2, yy+2, fill="#ff7968", outline="")
                elif self.span <= 64:
                    c.create_oval(x-3, yy-3, x+3, yy+3, fill=WHITE, outline="")
        else:
            label(w/2, (top+base)/2, "Нет снимка WAVE")
        label(20, base+51, "ЭФИР" if self.live else "ИСТОРИЯ", 14, GREEN, "w")
        label(w-20, base+51, f"Среднее  {f.mean:.1f}     •     {f.fs} Гц", 14, "#ffd875", "e")
        for i, db in enumerate(f.bands):
            x = (i+.5)*w/8
            height = max(0, min(1, (db+60)/60))*(h-base-119)
            c.create_rectangle(x-w/20, h-33-height, x+w/20, h-33, fill="#318bbd", outline="")
            label(x, h-49-height, f"{db:.1f}", 13)
            label(x, h-16, f"Канал {i+1}", 12)


if __name__ == "__main__":
    window = tk.Tk()
    Scope(window)
    window.mainloop()
