@echo off
rem Builds DebrisSpawner.dll (Release, x64) into the same folder as this script.
rem Needs the free "Build Tools for Visual Studio" with the "Desktop development with C++" workload. No full Visual Studio required.
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo Build Tools not found. Install "Build Tools for Visual Studio" with the Desktop development with C++ workload. & pause & exit /b 1 )
set "MSBUILD="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do set "MSBUILD=%%i"
if not defined MSBUILD ( echo MSBuild not found. Re-run the Build Tools installer and tick Desktop development with C++. & pause & exit /b 1 )
"%MSBUILD%" "%~dp0DebrisSpawner.vcxproj" /p:Configuration=Release /p:Platform=x64 /p:DeployToGame=false /v:minimal
if errorlevel 1 ( echo. & echo BUILD FAILED. & pause & exit /b 1 )
copy /y "%~dp0bin\Release\DebrisSpawner.dll" "%~dp0DebrisSpawner.dll" >nul
echo. & echo Done. DebrisSpawner.dll is in: %~dp0
pause
