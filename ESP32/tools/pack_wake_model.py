"""Подготавливает встроенные модели через упаковщик ESP-SR."""

import argparse
import pathlib
import shutil
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("vendor", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--vadnet", action="store_true")
    parser.add_argument("--nsnet", action="store_true")
    args = parser.parse_args()
    vendor = args.vendor
    output = args.output
    sys.path.insert(0, str(vendor))
    from movemodel import copy_wn10_model
    from pack_model import pack_models

    name = "wn10_ru_privetesp"
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        directory = pathlib.Path(temp)
        copy_wn10_model(str(vendor / "wakenet_model" / name), str(directory / name), "esp32s3")
        if args.vadnet:
            vadnet = "vadnet1_medium"
            shutil.copytree(vendor / "vadnet_model" / vadnet, directory / vadnet)
        if args.nsnet:
            nsnet = "nsnet2"
            shutil.copytree(vendor / "nsnet_model" / nsnet, directory / nsnet)
        pack_models(str(directory), output.name)
        data = (directory / output.name).read_bytes()
        if not output.exists() or output.read_bytes() != data:
            output.write_bytes(data)


if __name__ == "__main__":
    main()
