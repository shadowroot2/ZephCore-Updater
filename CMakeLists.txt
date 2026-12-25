cmake_minimum_required(VERSION 3.16)
# Плата: по умолчанию ESP32-S3-N16R8, для M5Stack StickS3 - ZU_BOARD=sticks3.
# У каждой свой build и sdkconfig: idf.py -B build-sticks3 -D ZU_BOARD=sticks3 build
set(ZU_BOARD "" CACHE STRING "Плата: пусто или sticks3")
set(ZU_NAME zephcore-updater)
if(ZU_BOARD STREQUAL "sticks3")
    set(ZU_NAME zephcore-updater-sticks3)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.sticks3")
elseif(ZU_BOARD)
    message(FATAL_ERROR "Неизвестная плата: ${ZU_BOARD}")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Номер поднимать только при выпуске релиза, между релизами - прежний с пометкой -dev
set(PROJECT_VER "1.6.0-dev")
project(${ZU_NAME})

# Готовая прошивка с версией в имени: firmware/zephcore-updater-1.1.0.bin
add_custom_target(firmware_copy ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_SOURCE_DIR}/firmware
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/${ZU_NAME}.bin
            ${CMAKE_SOURCE_DIR}/firmware/${ZU_NAME}-${PROJECT_VER}.bin
    DEPENDS gen_project_binary)
