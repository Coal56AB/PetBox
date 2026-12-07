"""Совместимый запуск сервера сообщений из прежнего пути."""

import sys
from pathlib import Path


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "Server"))
from Messages import message_server


def __getattr__(name):
    return getattr(message_server, name)


if __name__ == "__main__":
    message_server.cli()
