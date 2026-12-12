# Сборка MBVSim под Windows. Поддерживаются MSVC (Visual Studio) и MinGW-w64.
#
#   MSVC:    cmake -B build -G "Visual Studio 17 2022" -A x64
#            cmake --build build --config Release
#
#   MinGW:   cmake -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
#            cmake --build build
#
# Результат: build/MBVSim.exe — самодостаточный файл без внешних DLL.

cmake_minimum_required(VERSION 3.16)
project(MBVSim VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(WARNING "MBVSim рассчитан на Windows: COM-порт и интерфейс используют Win32 API. "
                    "Вне Windows собираются только тесты ядра.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ----------------------------------------------------------------- ядро -----
set(CORE_SOURCES
    src/core/crc.cpp
    src/core/types.cpp
    src/core/tag.cpp
    src/core/event.cpp
    src/core/datamodel.cpp
    src/core/pdu.cpp
    src/core/framer.cpp
    src/core/traffic.cpp
    src/core/project.cpp
    src/core/engine.cpp
    src/io/serialport.cpp
    src/io/socket.cpp
    src/io/channels.cpp
    src/io/netlib_abi.cpp
    src/io/mbplus.cpp
    src/io/mbplus_virtual.cpp
    src/io/mbplus_scan.cpp
    src/core/iecpoint.cpp
    src/proto/iec/asdu.cpp
    src/proto/iec/apci.cpp
    src/proto/iec/ft12.cpp
    src/proto/iec/collect.cpp
    src/proto/iec/command.cpp
    src/proto/iec104.cpp
    src/proto/iec101.cpp
    src/core/mbusrecord.cpp
    src/core/bacobject.cpp
    src/proto/bacnet/baccodec.cpp
    src/proto/bacnetproto.cpp
    src/core/eippoint.cpp
    src/proto/eip/eipcodec.cpp
    src/proto/eipproto.cpp
    src/proto/mbus/mbuscodec.cpp
    src/proto/mbusproto.cpp
    src/proto/modbus.cpp
    src/config/json.cpp
    src/config/project_io.cpp
)

set(UI_SOURCES
    src/ui/theme.cpp
    src/ui/main.cpp
    src/ui/dock.cpp
    src/ui/panels.cpp
    src/ui/dialogs.cpp
    src/ui/commands.cpp
)

# -------------------------------------------------------------- программа ---
if(WIN32)
    add_executable(MBVSim WIN32 ${CORE_SOURCES} ${UI_SOURCES} src/ui/app.rc)

    target_compile_definitions(MBVSim PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
        WINVER=0x0A00 _WIN32_WINNT=0x0A00)

    target_link_libraries(MBVSim PRIVATE
        comctl32 comdlg32 uxtheme advapi32 ws2_32 setupapi shlwapi gdi32 msimg32 user32 ole32 uuid)

    if(MSVC)
        target_compile_options(MBVSim PRIVATE /W4 /permissive- /utf-8 /MP)
        target_link_options(MBVSim PRIVATE /SUBSYSTEM:WINDOWS)
        # Статическая линковка рантайма — exe без vcruntime*.dll
        set_property(TARGET MBVSim PROPERTY
                     MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        target_compile_options(MBVSim PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_link_options(MBVSim PRIVATE
            -mwindows -static -static-libgcc -static-libstdc++ -Wl,--gc-sections)
        target_compile_options(MBVSim PRIVATE -ffunction-sections -fdata-sections)
    endif()
endif()

# ------------------------------------------------------------------ тесты ---
option(MBVSIM_BUILD_TESTS "Собирать тесты" ON)

if(MBVSIM_BUILD_TESTS)
    enable_testing()

    add_executable(test_core tests/test_core.cpp ${CORE_SOURCES})
    add_executable(test_engine tests/test_engine.cpp ${CORE_SOURCES})
    add_executable(test_serial tests/test_serial.cpp ${CORE_SOURCES})
    add_executable(test_iec tests/test_iec.cpp ${CORE_SOURCES})
    add_executable(test_mbus tests/test_mbus.cpp ${CORE_SOURCES})
    add_executable(test_bacnet tests/test_bacnet.cpp ${CORE_SOURCES})
    add_executable(test_eip tests/test_eip.cpp ${CORE_SOURCES})

    # Проверка соединения Modbus Plus — не тест, а инструмент: её запускают
    # руками на машине с платой. Поэтому в набор ctest она не входит, а
    # кладётся туда же, куда и тесты (в D:\MBV антивирус бинарники удаляет).
    add_executable(mbv_test_mbplus tools/mbplus_check.cpp ${CORE_SOURCES})

    foreach(t test_core test_engine test_serial test_iec test_mbus test_bacnet test_eip
              mbv_test_mbplus)
        target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
                                                WINVER=0x0A00 _WIN32_WINNT=0x0A00)
        if(WIN32)
            target_link_libraries(${t} PRIVATE ws2_32 setupapi ole32 uuid)
            if(NOT MSVC)
                target_link_options(${t} PRIVATE -static)
            endif()
        else()
            find_package(Threads REQUIRED)
            target_link_libraries(${t} PRIVATE Threads::Threads)
        endif()
        if(MSVC)
            target_compile_options(${t} PRIVATE /utf-8)
        endif()
    endforeach()

    set_target_properties(mbv_test_mbplus PROPERTIES
                          RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

    # test_serial требует пары связанных COM-портов, поэтому в набор не входит.
    # mbv_test_mbplus требует платы Modbus Plus — тоже запускается руками.
    add_test(NAME core   COMMAND test_core)
    add_test(NAME engine COMMAND test_engine)
    add_test(NAME iec    COMMAND test_iec)
    add_test(NAME mbus   COMMAND test_mbus)
    add_test(NAME bacnet COMMAND test_bacnet)
    add_test(NAME eip    COMMAND test_eip)
endif()

install(TARGETS MBVSim RUNTIME DESTINATION .)
