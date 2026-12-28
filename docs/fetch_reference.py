"""Загрузка автономной справки Arduino-ESP32. Требуется Python 3.10+."""
import argparse
from pathlib import Path
import shutil
import tempfile
import urllib.request
import zipfile

# Фиксируем коммиты официальных тегов, чтобы справка не менялась при обновлении сайта.
VERSIONS = {
    "3.3.12": "94afccf35fb1e401facddbcf9e13bcf7c76a31d8",
    "4.0.0": "bc8ab15634eb0402d39e1e259a5a4a29be3e6e1c",
}
DEST = Path(__file__).resolve().parent / "vendor"


def extract(version, archive):
    # В каталоге docs нет файлов примеров, которые Sphinx подставляет при сборке.
    # Сохраняем также исходники ядра и библиотек с исходными относительными путями.
    root = f"arduino-esp32-{version}/"
    with zipfile.ZipFile(archive) as source:
        if source.comment.decode() != VERSIONS[version]:
            raise ValueError(f"Архив не соответствует тегу {version}")
        for name in source.namelist():
            if name.startswith(tuple(root + part for part in
                                     ("docs/", "cores/esp32/", "libraries/", "variants/esp32/", "LICENSE.md"))):
                source.extract(name, DEST)
    print(version, DEST / root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archives", type=Path, help="Каталог с архивами <версия>.zip")
    args = parser.parse_args()
    for version in VERSIONS:
        if args.archives:
            extract(version, args.archives / f"{version}.zip")
        else:
            url = f"https://codeload.github.com/espressif/arduino-esp32/zip/refs/tags/{version}"
            with tempfile.TemporaryFile() as temp:
                with urllib.request.urlopen(url, timeout=300) as response:
                    shutil.copyfileobj(response, temp)
                extract(version, temp)
