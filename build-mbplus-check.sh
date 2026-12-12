#!/bin/bash
# Кросс-сборка проверки соединения Modbus Plus (MinGW-w64, 64 разряда).
# Результат: build/tests/mbv_test_mbplus.exe — консольная программа, которую
# запускают руками на машине с платой Modbus Plus.
#
# Имя и папка выбраны нарочно: в D:\MBV антивирус удаляет собранные бинарники,
# поэтому всё, кроме MBVSim.exe, живёт в build\tests\ и называется mbv_test_*.
set -e
cd "$(dirname "$0")"

CXX=${CXX:-x86_64-w64-mingw32-g++}
OUT=build/tests
mkdir -p $OUT

CXXFLAGS="-std=c++20 -O2 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN \
 -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -ffunction-sections -fdata-sections \
 -Wall -Wextra -Wno-unused-parameter"
LDFLAGS="-static -static-libgcc -static-libstdc++ -Wl,--gc-sections -s"
LIBS="-lws2_32 -lsetupapi -lole32 -luuid"

SRC="src/core/crc.cpp src/core/types.cpp src/core/tag.cpp src/core/event.cpp \
 src/core/datamodel.cpp src/core/pdu.cpp src/core/framer.cpp src/core/traffic.cpp \
 src/core/project.cpp src/core/iecpoint.cpp src/core/mbusrecord.cpp \
 src/core/bacobject.cpp src/core/eippoint.cpp \
 src/proto/mbus/mbuscodec.cpp src/proto/eip/eipcodec.cpp src/proto/bacnet/baccodec.cpp \
 src/proto/iec/asdu.cpp \
 src/io/serialport.cpp src/io/socket.cpp src/io/netlib_abi.cpp src/io/mbplus.cpp src/io/mbplus_virtual.cpp"

echo "== Компиляция =="
$CXX $CXXFLAGS tools/mbplus_check.cpp $SRC -o $OUT/mbv_test_mbplus.exe $LDFLAGS $LIBS

ls -la $OUT/mbv_test_mbplus.exe
echo "Готово: $OUT/mbv_test_mbplus.exe"
