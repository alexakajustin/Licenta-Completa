@echo off
rem Builds the Jolt Physics library, the one part that has to be built before the engine.
rem Run it once after cloning. Needs Visual Studio 2026 with "Desktop development with C++".
setlocal
cd /d "%~dp0Project\OPENGL-Course\Real OpenGL Project\External Libs\joltphysics\Build" || goto failed

set "CMAKE=cmake"
where cmake >nul 2>nul && goto found
rem The one that comes with Visual Studio
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do set "VS=%%i"
set "CMAKE=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" (
	echo CMake was not found. Install it from cmake.org, or add "C++ CMake tools" in the Visual Studio Installer.
	goto failed
)
:found
"%CMAKE%" -S . -B VS2026_CL -G "Visual Studio 18 2026" -A x64 -DUSE_STATIC_MSVC_RUNTIME_LIBRARY=OFF || goto failed
"%CMAKE%" --build VS2026_CL --config Release --target Jolt || goto failed
"%CMAKE%" --build VS2026_CL --config Debug --target Jolt || goto failed
echo.
echo Done. Now open "Project\OPENGL-Course\Real OpenGL Project.sln", choose Release and x64, and press F5.
if not defined CI pause
exit /b 0

:failed
echo.
echo Setup did not finish. See the messages above.
if not defined CI pause
exit /b 1
