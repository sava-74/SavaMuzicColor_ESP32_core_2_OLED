"""Автономный просмотрщик для существующего журнала SavaFFT8. Только Python 3."""
import argparse
import json
from pathlib import Path


def export_scope(log):
    log = Path(log)
    if log.suffix.lower() not in (".log", ".txt"):
        raise ValueError("Выберите журнал .log или .txt")
    template = Path(__file__).with_name("scope.html").read_text(encoding="utf-8")
    marker = "const embedded = null;"
    if template.count(marker) != 1:
        raise ValueError("Проверьте версию scope.html")
    # Журнал с порта — данные. Не позволяем ему закрыть тег script в HTML.
    text = log.read_text(encoding="utf-8", errors="replace")
    payload = json.dumps(text, ensure_ascii=True).replace("<", r"\u003c")
    html = template.replace(marker, "const embedded = " + payload + ";")
    target = log.with_suffix(".html")
    # Повторный экспорт не должен перезаписать вручную размеченную осциллограмму.
    index = 1
    while target.exists():
        target = log.with_name(f"{log.stem}_{index}.html")
        index += 1
    with target.open("x", encoding="utf-8") as out:
        out.write(html)
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    print(export_scope(parser.parse_args().log))
