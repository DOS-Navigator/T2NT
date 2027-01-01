@echo off
REM ---------------------------------------------------------------------------
REM Build t2nt natively on Windows. No CMake, no Flex/Bison, no MSYS/Cygwin.
REM Tries MSVC (cl) first, then MinGW g++, then clang++.
REM   build.bat          - build to bin\t2nt.exe
REM   build.bat clean    - remove build output
REM ---------------------------------------------------------------------------
setlocal EnableDelayedExpansion

set "ROOT=%~dp0"
set "SRC=%ROOT%src"
set "OUT=%ROOT%bin"

if /I "%~1"=="clean" (
    echo Cleaning...
    if exist "%OUT%"   rmdir /s /q "%OUT%"
    if exist "%ROOT%build" rmdir /s /q "%ROOT%build"
    exit /b 0
)

if not exist "%OUT%" mkdir "%OUT%"

set "FILES=%SRC%\main.cpp %SRC%\lexer\lexer.cpp %SRC%\macro\macro.cpp %SRC%\parser\parser.cpp %SRC%\ir\ir.cpp %SRC%\expr\expr.cpp %SRC%\codegen\nasmgen.cpp"

REM --- locate MSVC if cl is not already on PATH -------------------------------
where cl >nul 2>&1
if errorlevel 1 (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" (
        for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
            if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" (
                echo Activating MSVC from %%i
                call "%%i\VC\Auxiliary\Build\vcvars64.bat" >nul
            )
        )
    )
)

where cl >nul 2>&1
if not errorlevel 1 (
    echo Building with MSVC...
    cl /nologo /std:c++17 /EHsc /W4 /O2 /D_CRT_SECURE_NO_WARNINGS ^
       /I"%SRC%" %FILES% /Fe:"%OUT%\t2nt.exe" /Fo:"%OUT%\\"
    if errorlevel 1 exit /b 1
    goto done
)

where g++ >nul 2>&1
if not errorlevel 1 (
    echo Building with g++...
    g++ -std=c++17 -O2 -Wall -Wextra -I"%SRC%" %FILES% -o "%OUT%\t2nt.exe"
    if errorlevel 1 exit /b 1
    goto done
)

where clang++ >nul 2>&1
if not errorlevel 1 (
    echo Building with clang++...
    clang++ -std=c++17 -O2 -Wall -Wextra -I"%SRC%" %FILES% -o "%OUT%\t2nt.exe"
    if errorlevel 1 exit /b 1
    goto done
)

echo ERROR: no C++ compiler found ^(need cl, g++ or clang++^).
exit /b 1

:done
echo.
echo Built: %OUT%\t2nt.exe
"%OUT%\t2nt.exe" --help >nul 2>&1
if errorlevel 1 (
    echo WARNING: built binary did not run cleanly.
    exit /b 1
)
echo Smoke test passed.
exit /b 0
