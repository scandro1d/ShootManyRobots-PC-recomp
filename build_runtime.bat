@echo off
rem Developer build of ShootManyRobots.exe (runtime + recompiled game) with clang-cl and Ninja.
rem (Hard-coded tool paths; players use Builder.exe / build_game.bat instead.)
rem usage: build_runtime.bat [Release|RelWithDebInfo|Debug] [specific ninja targets...]
setlocal
set "CONFIG=%~1"
if "%CONFIG%"=="" set "CONFIG=Release"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "PATH=C:\Program Files\LLVM\bin;C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
cd /d "%~dp0" || exit /b 1
set "BUILD=build\%CONFIG%"
if not exist "%BUILD%\build.ninja" cmake -S runtime -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl || exit /b 1

rem Collect any extra arguments as explicit targets.
shift
set "TARGETS="
:collect
if "%~1"=="" goto build
set "TARGETS=%TARGETS% %1"
shift
goto collect

:build
rem Each generated file needs ~1-2 GB to compile; keep parallelism modest.
if "%TARGETS%"=="" set "TARGETS=ShootManyRobots"
ninja -C "%BUILD%" -j 10 %TARGETS% || exit /b 1
echo BUILD OK
