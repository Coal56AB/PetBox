cmake_minimum_required(VERSION 3.16)
# Только приложение, его зависимости и служебная среда языков PlatformIO.
set(COMPONENTS src __pio_env)
set(PROJECT_VER "0.1.0")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(petbox)
