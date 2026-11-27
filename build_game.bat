@echo off
rem Shoot Many Robots Recomp - builds ShootManyRobots.exe from your own copy of the game.
rem Builder.exe runs this script; it can also be run by hand:
rem
rem   build_game.bat "<game folder>" "<output folder>" [jobs]
rem
rem <game folder>   the extracted XBLA game: the folder that contains default.xex and Data\
rem <output folder> where ShootManyRobots.exe is put (created if needed)
rem [jobs]          parallel compile jobs (default: chosen from CPU cores and memory)
rem
rem Needs: Visual Studio 2022 (or newer) or its Build Tools with "Desktop development with C++"
rem (incl. "C++ Clang tools for Windows" and "C++ CMake tools"), and Python 3.
setlocal EnableExtensions
set "SRC=%~dp0"
set "SRC=%SRC:~0,-1%"
set "GAME=%~f1"
set "OUT=%~f2"
set "JOBS=%~3"
set "EXPECTED_XEX_SHA256=3D9D3517AA1DC07EC45D8C80100EE84D2B0FF8B6302CAFA944DF3D1153777D1F"

if "%~1"=="" goto usage
if "%~2"=="" goto usage

echo [1/6] Checking the build tools
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo ERROR: Visual Studio 2022 or the Visual Studio 2022 Build Tools are not installed.
    exit /b 1
)
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -version 17.0 -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
    echo ERROR: Visual Studio was found without the C++ tools. In the Visual Studio Installer, add "Desktop development with C++".
    exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo ERROR: Could not set up the Visual Studio C++ environment.
    exit /b 1
)
rem clang-cl: a standalone LLVM install if there is one, otherwise the one that comes with Visual Studio.
set "CLANGDIR="
if exist "%ProgramFiles%\LLVM\bin\clang-cl.exe" set "CLANGDIR=%ProgramFiles%\LLVM\bin"
if not defined CLANGDIR if exist "%VS%\VC\Tools\Llvm\x64\bin\clang-cl.exe" set "CLANGDIR=%VS%\VC\Tools\Llvm\x64\bin"
if not defined CLANGDIR (
    echo ERROR: clang-cl was not found. In the Visual Studio Installer, add "C++ Clang tools for Windows" ^(or install LLVM^).
    exit /b 1
)
set "PATH=%CLANGDIR%;%PATH%;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
where cmake >nul 2>nul || (
    echo ERROR: CMake was not found. In the Visual Studio Installer, add "C++ CMake tools for Windows".
    exit /b 1
)
where ninja >nul 2>nul || (
    echo ERROR: Ninja was not found. In the Visual Studio Installer, add "C++ CMake tools for Windows".
    exit /b 1
)
set "PYTHON="
python -c "import sys; sys.exit(sys.version_info[0] != 3)" >nul 2>nul && set "PYTHON=python"
if not defined PYTHON py -3 -c "import sys" >nul 2>nul && for /f "usebackq delims=" %%i in (`py -3 -c "import sys; print(sys.executable)"`) do set "PYTHON=%%i"
if not defined PYTHON (
    echo ERROR: Python 3 was not found. Install it from python.org and tick "Add python.exe to PATH".
    exit /b 1
)
rem "call" first, so cmd does not strip the quotes around the Python path.
set "PYTHON_EXE="
for /f "usebackq delims=" %%i in (`call "%PYTHON%" -c "import sys; print(sys.executable)"`) do set "PYTHON_EXE=%%i"
if not defined PYTHON_EXE (
    echo ERROR: Python 3 was found but could not be started: "%PYTHON%"
    exit /b 1
)
echo     Visual Studio: %VS%
echo     clang-cl:      %CLANGDIR%
echo     Python:        %PYTHON_EXE%

echo [2/6] Checking the game files
if not exist "%GAME%\default.xex" (
    echo ERROR: default.xex was not found in "%GAME%". Choose the extracted game folder that contains default.xex and Data.
    exit /b 1
)
if not exist "%GAME%\Data\" (
    echo ERROR: The Data folder was not found in "%GAME%". Choose the extracted game folder that contains default.xex and Data.
    exit /b 1
)
set "XEX_SHA256="
for /f "usebackq delims=" %%i in (`powershell -NoProfile -Command "(Get-FileHash -Algorithm SHA256 -LiteralPath $env:GAME\default.xex).Hash"`) do set "XEX_SHA256=%%i"
if /i not "%XEX_SHA256%"=="%EXPECTED_XEX_SHA256%" (
    echo ERROR: This default.xex is not the version the recompilation was made for.
    echo        expected SHA-256 %EXPECTED_XEX_SHA256%
    echo        found    SHA-256 %XEX_SHA256%
    exit /b 1
)
echo     default.xex matches the supported version.

if not defined JOBS for /f "usebackq delims=" %%i in (`powershell -NoProfile -Command "$m=[int]((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory/2GB); [math]::Max(1,[math]::Min([int]$env:NUMBER_OF_PROCESSORS,$m))"`) do set "JOBS=%%i"
if not defined JOBS set "JOBS=4"
set "BUILD=%SRC%\build"

echo [3/6] Building the recompiler (XenonRecomp)
cmake -S "%SRC%\tools\XenonRecomp" -B "%BUILD%\xenonrecomp" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl
if errorlevel 1 goto failed
cmake --build "%BUILD%\xenonrecomp" --target XenonRecomp -j %JOBS%
if errorlevel 1 goto failed

echo [4/6] Recompiling default.xex to C++ (takes a few minutes)
rem XenonRecomp reads paths relative to its config file, so the config and a copy of
rem default.xex go into one work folder; the copy is deleted afterwards.
set "WORK=%BUILD%\recomp"
if exist "%WORK%" rmdir /s /q "%WORK%"
mkdir "%WORK%" || goto failed
copy /y "%GAME%\default.xex" "%WORK%\default.xex" >nul || goto failed
powershell -NoProfile -Command "$t = [IO.File]::ReadAllText([IO.Path]::Combine($env:SRC, 'config\SMR.toml')); $q = [char]34; $t = $t -replace '(?m)^file_path = .*$', ('file_path = ' + $q + 'default.xex' + $q) -replace '(?m)^out_directory_path = .*$', ('out_directory_path = ' + $q + '../../ppc' + $q) -replace '(?m)^switch_table_file_path = .*$', ('switch_table_file_path = ' + $q + '../../config/SMR_switch_tables.toml' + $q); [IO.File]::WriteAllText([IO.Path]::Combine($env:WORK, 'SMR.toml'), $t)"
if errorlevel 1 goto failed
if exist "%SRC%\ppc" rmdir /s /q "%SRC%\ppc"
mkdir "%SRC%\ppc" || goto failed
"%BUILD%\xenonrecomp\XenonRecomp\XenonRecomp.exe" "%WORK%\SMR.toml" "%SRC%\tools\XenonRecomp\XenonUtils\ppc_context.h"
set "RECOMP_ERR=%ERRORLEVEL%"
del /q "%WORK%\default.xex" >nul 2>nul
if not "%RECOMP_ERR%"=="0" goto failed
if not exist "%SRC%\ppc\ppc_func_mapping.cpp" (
    echo ERROR: The recompiler did not produce any code.
    exit /b 1
)

echo [5/6] Compiling the game (the longest step: 10-40 minutes, using %JOBS% jobs)
cmake -S "%SRC%\runtime" -B "%BUILD%\game" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl "-DPython3_EXECUTABLE=%PYTHON_EXE%"
if errorlevel 1 goto failed
cmake --build "%BUILD%\game" --target ShootManyRobots -j %JOBS%
if errorlevel 1 goto failed

echo [6/6] Copying ShootManyRobots.exe to "%OUT%"
if not exist "%OUT%" mkdir "%OUT%" || goto failed
copy /y "%BUILD%\game\ShootManyRobots.exe" "%OUT%\ShootManyRobots.exe" >nul || goto failed
rem The game reads its folder from smr_game_path.txt (UTF-8) next to the exe.
powershell -NoProfile -Command "[IO.File]::WriteAllText([IO.Path]::Combine($env:OUT, 'smr_game_path.txt'), $env:GAME)"
if errorlevel 1 goto failed
echo DONE: "%OUT%\ShootManyRobots.exe"
exit /b 0

:failed
echo ERROR: The build failed. See the messages above.
exit /b 1

:usage
echo usage: build_game.bat "<game folder>" "<output folder>" [jobs]
exit /b 2
