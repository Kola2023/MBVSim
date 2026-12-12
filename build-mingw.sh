#!/bin/bash
# Кросс-сборка Windows-версии MBVSim из Linux (MinGW-w64).
# Результат: build/MBVSim.exe — один файл, без внешних DLL.
set -e
cd "$(dirname "$0")"

CXX=${CXX:-x86_64-w64-mingw32-g++}
RC=${RC:-x86_64-w64-mingw32-windres}
OUT=${OUT:-build}
mkdir -p $OUT

CXXFLAGS="-std=c++20 -O2 -municode -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN \
 -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -ffunction-sections -fdata-sections \
 -fno-exceptions-disabled -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type"
CXXFLAGS="${CXXFLAGS/-fno-exceptions-disabled/}"

LDFLAGS="-mwindows -static -static-libgcc -static-libstdc++ -Wl,--gc-sections -s"
LIBS="-lcomctl32 -lcomdlg32 -luxtheme -ladvapi32 -lws2_32 -lsetupapi -lshlwapi -lgdi32 -lmsimg32 -luser32 -lkernel32 -lole32 -luuid"

SRC="src/core/crc.cpp src/core/types.cpp src/core/tag.cpp src/core/event.cpp src/core/datamodel.cpp src/core/pdu.cpp \
 src/core/framer.cpp src/core/traffic.cpp src/core/project.cpp src/core/engine.cpp \
 src/io/serialport.cpp src/io/socket.cpp src/io/channels.cpp \
 src/io/netlib_abi.cpp src/io/mbplus.cpp src/io/mbplus_virtual.cpp src/io/mbplus_scan.cpp src/core/iecpoint.cpp src/proto/iec/asdu.cpp src/proto/iec/apci.cpp src/proto/iec/ft12.cpp src/proto/iec/collect.cpp src/proto/iec/command.cpp src/proto/iec104.cpp src/proto/iec101.cpp src/core/mbusrecord.cpp src/proto/mbus/mbuscodec.cpp src/proto/mbusproto.cpp src/core/bacobject.cpp src/proto/bacnet/baccodec.cpp src/proto/bacnetproto.cpp src/core/eippoint.cpp src/proto/eip/eipcodec.cpp src/proto/eipproto.cpp \
 src/proto/modbus.cpp \
 src/config/json.cpp src/config/project_io.cpp \
 src/ui/theme.cpp src/ui/main.cpp src/ui/dock.cpp src/ui/panels.cpp src/ui/dialogs.cpp src/ui/commands.cpp"

echo "== Ресурсы =="
$RC -c 65001 -I src/ui -O coff src/ui/app.rc -o $OUT/app.res

echo "== Компиляция =="
$CXX $CXXFLAGS $SRC $OUT/app.res -o $OUT/MBVSim.exe $LDFLAGS $LIBS

ls -la $OUT/MBVSim.exe
echo "Готово: $OUT/MBVSim.exe"
