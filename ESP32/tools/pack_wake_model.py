"""Подготавливает встроенную модель через упаковщик официального ESP-SR."""

import pathlib
import sys
import tempfile


def main():
    vendor = pathlib.Path(sys.argv[1])
    output = pathlib.Path(sys.argv[2])
    sys.path.insert(0, str(vendor))
    from movemodel import copy_wn10_model
    from pack_model import pack_models

    name = "wn10_ru_privetesp"
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        directory = pathlib.Path(temp)
        copy_wn10_model(str(vendor / "wakenet_model" / name), str(directory / name), "esp32s3")
        pack_models(str(directory), output.name)
        data = (directory / output.name).read_bytes()
        if not output.exists() or output.read_bytes() != data:
            output.write_bytes(data)


if __name__ == "__main__":
    main()
