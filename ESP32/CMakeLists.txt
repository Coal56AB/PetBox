cmake_minimum_required(VERSION 3.16)
# Только приложение, его зависимости и служебная среда языков PlatformIO.
set(COMPONENTS src __pio_env)
set(PROJECT_VER "0.1.0")

# FatFs собирается с exFAT из локальной копии компонента текущей версии ESP-IDF.
set(petbox_idf_fatfs "$ENV{IDF_PATH}/components/fatfs")
set(petbox_fatfs "${CMAKE_BINARY_DIR}/petbox_components/fatfs")
set(petbox_ffconf "${petbox_idf_fatfs}/src/ffconf.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${petbox_ffconf}")
file(COPY "${petbox_idf_fatfs}/" DESTINATION "${petbox_fatfs}" PATTERN "ffconf.h" EXCLUDE)
file(READ "${petbox_ffconf}" petbox_fatfs_config)
string(REGEX REPLACE "#define[ \t]+FF_FS_EXFAT[ \t]+0" "#define FF_FS_EXFAT 1" petbox_exfat_config "${petbox_fatfs_config}")
if(petbox_exfat_config STREQUAL petbox_fatfs_config)
    message(FATAL_ERROR "PetBox: FF_FS_EXFAT is missing or changed in ESP-IDF FatFs")
endif()
# В ESP-IDF 5.5 ветка exFAT использует FF_USE_LABEL и как выражение C.
string(REGEX REPLACE "#define[ \t]+FF_USE_LABEL[ \t]+CONFIG_FATFS_USE_LABEL"
    "#ifdef CONFIG_FATFS_USE_LABEL\n#define FF_USE_LABEL 1\n#else\n#define FF_USE_LABEL 0\n#endif"
    petbox_exfat_config "${petbox_exfat_config}")
file(WRITE "${petbox_fatfs}/src/ffconf.h" "${petbox_exfat_config}")
list(APPEND EXTRA_COMPONENT_DIRS "${petbox_fatfs}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(petbox_image_name petbox)
if(PETBOX_GIFT)
    set(petbox_image_name petbox_gift)
endif()
project(${petbox_image_name})
