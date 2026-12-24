cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Поднимать при каждой сборке, которую ставят на плату
set(PROJECT_VER "1.4.3-dev")
project(zephcore-updater)

# Готовая прошивка с версией в имени: firmware/zephcore-updater-1.1.0.bin
add_custom_target(firmware_copy ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_SOURCE_DIR}/firmware
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/zephcore-updater.bin
            ${CMAKE_SOURCE_DIR}/firmware/zephcore-updater-${PROJECT_VER}.bin
    DEPENDS gen_project_binary)
