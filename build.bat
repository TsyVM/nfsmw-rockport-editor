@echo off
setlocal EnableDelayedExpansion
rem ============================================================================
rem  NFSMW Map Editor - Windows build script
rem  Default: builds the GUI editor (MapEditor.exe) only.
rem
rem  Usage:
rem    build.bat            GUI editor, Release (default)
rem    build.bat debug      GUI editor, Debug
rem    build.bat cli        MapCLI.exe only (headless tool, optional)
rem    build.bat all        GUI + CLI
rem    build.bat clean      Delete the build directory
rem ============================================================================

cd /d "%~dp0"

set CONFIG=Release
set GUI=ON
set CLI=OFF
set TARGET=MapEditor
set EXITCODE=0
if /i "%1"=="debug" set CONFIG=Debug
if /i "%1"=="cli" (
    set GUI=OFF
    set CLI=ON
    set TARGET=MapCLI
)
if /i "%1"=="all" (
    set CLI=ON
    set TARGET=
)
if /i "%1"=="clean" (
    echo Removing build directory...
    if exist build rmdir /s /q build
    echo Done.
    goto :end
)

rem --- Locate CMake -----------------------------------------------------------
where cmake >nul 2>nul
if errorlevel 1 (
    echo [ERROR] cmake not found in PATH.
    echo         Install it from https://cmake.org/download/ or via
    echo         "winget install Kitware.CMake", then reopen this terminal.
    set EXITCODE=1
    goto :end
)

rem --- Locate vcpkg -----------------------------------------------------------
set TOOLCHAIN=
if defined VCPKG_ROOT (
    if exist "%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake" (
        set "TOOLCHAIN=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake"
    )
)
if not defined TOOLCHAIN (
    for %%D in ("C:\vcpkg" "C:\dev\vcpkg" "C:\tools\vcpkg" "%USERPROFILE%\vcpkg" "%~dp0vcpkg") do (
        if exist "%%~D\scripts\buildsystems\vcpkg.cmake" (
            set "TOOLCHAIN=%%~D\scripts\buildsystems\vcpkg.cmake"
            goto :found_vcpkg
        )
    )
)
:found_vcpkg

if not defined TOOLCHAIN (
    echo [ERROR] vcpkg not found.
    echo.
    echo   Install it once with:
    echo     git clone https://github.com/microsoft/vcpkg C:\vcpkg
    echo     C:\vcpkg\bootstrap-vcpkg.bat
    echo     setx VCPKG_ROOT C:\vcpkg
    echo.
    echo   Then reopen this terminal and run build.bat again.
    echo   Dependencies are installed automatically from vcpkg.json on first build.
    set EXITCODE=1
    goto :end
)
echo Using vcpkg toolchain: %TOOLCHAIN%

rem --- Configure ---------------------------------------------------------------
echo.
echo === Configuring (%CONFIG%, GUI=%GUI%, CLI=%CLI%) ===
rem Delete stale CMake cache so compiler-flag changes always take effect.
if exist build\CMakeCache.txt del /q build\CMakeCache.txt
cmake -B build -S . ^
    -DCMAKE_TOOLCHAIN_FILE="%TOOLCHAIN%" ^
    -DCMAKE_BUILD_TYPE=%CONFIG% ^
    -DNFSMW_BUILD_GUI=%GUI% ^
    -DNFSMW_BUILD_CLI=%CLI%
if errorlevel 1 (
    echo.
    echo [ERROR] CMake configure failed. The first run installs dependencies
    echo         through vcpkg and can take a while; check the log above.
    set EXITCODE=1
    goto :end
)

rem --- Build -------------------------------------------------------------------
echo.
echo === Building (this can take a few minutes the first time) ===
if defined TARGET (
    cmake --build build --config %CONFIG% --target %TARGET% --parallel
) else (
    cmake --build build --config %CONFIG% --parallel
)
if errorlevel 1 (
    echo.
    echo [ERROR] Build failed - see the compiler errors above.
    set EXITCODE=1
    goto :end
)

rem --- Report ------------------------------------------------------------------
echo.
set "BINDIR=build\bin"
if exist "build\bin\%CONFIG%" set "BINDIR=build\bin\%CONFIG%"
if /i "%GUI%"=="ON" if not exist "%BINDIR%\MapEditor.exe" (
    echo [ERROR] Build reported success but MapEditor.exe is missing.
    echo         Scroll up for compiler errors and report them.
    set EXITCODE=1
    goto :end
)
echo === Build succeeded ===
if exist "%BINDIR%\MapEditor.exe" echo   Editor : %BINDIR%\MapEditor.exe
if exist "%BINDIR%\MapCLI.exe"    echo   CLI    : %BINDIR%\MapCLI.exe
echo.
echo Quick start:
echo   %BINDIR%\MapEditor.exe "refernece\mwo\TRACKS\L2RA.BUN"
echo   (or launch it from anywhere and use File ^> Open Track)

:end
echo.
pause
exit /b %EXITCODE%
