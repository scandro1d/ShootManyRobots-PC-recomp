@echo off
rem Builds Builder.exe with the C# compiler that ships with Windows (.NET Framework 4).
rem usage: build_builder.bat [output folder]   (default: this folder)
setlocal
cd /d "%~dp0" || exit /b 1
set "OUTDIR=%~1"
if "%OUTDIR%"=="" set "OUTDIR=%~dp0"
set "CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if not exist "%CSC%" set "CSC=%WINDIR%\Microsoft.NET\Framework\v4.0.30319\csc.exe"
"%CSC%" /nologo /target:winexe /optimize+ /platform:anycpu /win32icon:Builder.ico /out:"%OUTDIR%\Builder.exe" ^
    /r:System.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll Builder.cs || exit /b 1
echo BUILD OK
