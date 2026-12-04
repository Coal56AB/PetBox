"""Восстанавливает конфигурацию Подарочной версии после смены среды PlatformIO."""

from pathlib import Path

Import("env")

managed = Path(env.subst("$PROJECT_DIR")) / "managed_components"
wake_model = managed / "espressif__esp-sr" / "model/wakenet_model/wn10_ru_privetesp/wn10_data_p1"

# При сборке другой среды менеджер удаляет её неиспользуемые компоненты.
# Новый проход CMake восстанавливает ESP-SR по отдельному lockfile Подарочной версии.
if not wake_model.is_file():
    (Path(env.subst("$BUILD_DIR")) / "CMakeCache.txt").unlink(missing_ok=True)
