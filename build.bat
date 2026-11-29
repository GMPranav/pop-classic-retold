@echo off
setlocal

set SCRIPT_DIR=%~dp0
rem C++ toolchain (w64devkit = gcc, cmake): the project's own tools\, then the shared folder named by CPP_DEPS_DIR, then PATH.
set DEV_PATH=
if exist "%SCRIPT_DIR%tools\w64devkit\bin" set DEV_PATH=%DEV_PATH%%SCRIPT_DIR%tools\w64devkit\bin;
if exist "%SCRIPT_DIR%tools\cmake\bin" set DEV_PATH=%DEV_PATH%%SCRIPT_DIR%tools\cmake\bin;
if defined CPP_DEPS_DIR if exist "%CPP_DEPS_DIR%\w64devkit\bin" set DEV_PATH=%DEV_PATH%%CPP_DEPS_DIR%\w64devkit\bin;
if defined CPP_DEPS_DIR if exist "%CPP_DEPS_DIR%\cmake\bin" set DEV_PATH=%DEV_PATH%%CPP_DEPS_DIR%\cmake\bin;
set PATH=%DEV_PATH%%PATH%

rem Debug (full logs) is the default so incremental builds stay incremental.
set DEBUG_FLAG=ON
set BUILD_TYPE=Debug

if "%~1"=="--release" goto set_release
if "%~1"=="-release" goto set_release

echo [BUILD] DEBUG mode (default): full logs, incremental build. Pass --release for a lean build.
goto run_cmake

:set_release
set DEBUG_FLAG=OFF
set BUILD_TYPE=Release
echo [BUILD] RELEASE mode (switching modes triggers a full rebuild)

:run_cmake
cmake -B build_app -G Ninja -DCMAKE_BUILD_TYPE=%BUILD_TYPE% -DENABLE_DEBUG=%DEBUG_FLAG%
if errorlevel 1 goto error

cmake --build build_app
if errorlevel 1 goto error

echo.
echo [BUILD] Build successful! Game executables deployed to game/
goto end

:error
echo.
echo [BUILD] Build failed with error %errorlevel%
exit /b %errorlevel%

:end
