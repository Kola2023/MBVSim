@echo off
rem ---------------------------------------------------------------------------
rem  Сборка MBVSim в Windows. Скрипт сам находит доступный компилятор:
rem  сначала пробует Visual Studio, затем MinGW-w64 из PATH.
rem
rem    build.bat            — сборка Release
rem    build.bat debug      — сборка Debug
rem    build.bat tests      — сборка и прогон тестов ядра
rem ---------------------------------------------------------------------------
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set CONFIG=Release
set RUNTESTS=0
if /i "%1"=="debug" set CONFIG=Debug
if /i "%1"=="tests" set RUNTESTS=1

where cmake >nul 2>nul
if errorlevel 1 goto :nocmake

rem --- Visual Studio ---------------------------------------------------------
cmake -B build -A x64 -DCMAKE_BUILD_TYPE=%CONFIG% >nul 2>nul
if not errorlevel 1 (
    echo [1/2] Конфигурация: Visual Studio x64
    cmake --build build --config %CONFIG% --parallel
    if errorlevel 1 goto :failed
    set OUT=build\%CONFIG%\MBVSim.exe
    goto :done
)

rem --- MinGW-w64 -------------------------------------------------------------
where g++ >nul 2>nul
if errorlevel 1 goto :notoolchain
echo [1/2] Конфигурация: MinGW-w64
rmdir /s /q build 2>nul
cmake -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=%CONFIG%
if errorlevel 1 goto :failed
cmake --build build --parallel
if errorlevel 1 goto :failed
set OUT=build\MBVSim.exe
goto :done

:done
echo.
echo [2/2] Готово: %OUT%
if "%RUNTESTS%"=="1" (
    echo.
    echo --- Тесты ядра ---
    ctest --test-dir build -C %CONFIG% --output-on-failure
)
exit /b 0

:nocmake
echo ОШИБКА: не найден cmake. Установите CMake и добавьте его в PATH:
echo    https://cmake.org/download/
exit /b 1

:notoolchain
echo ОШИБКА: не найден компилятор C++.
echo Установите одно из:
echo    - Visual Studio 2022 (Community) с компонентом "Разработка классических приложений на C++"
echo    - MSYS2 / MinGW-w64 (пакет mingw-w64-x86_64-gcc) и добавьте bin в PATH
exit /b 1

:failed
echo.
echo ОШИБКА сборки. Смотрите сообщения выше.
exit /b 1
