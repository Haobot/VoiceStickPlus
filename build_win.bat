@echo off
setlocal enabledelayedexpansion

cd /d "%~dp0"
set "ROOT_DIR=%cd%"
set "SOURCE_DIR=%ROOT_DIR%\desktop\windows"
set "BUILD_DIR=%SOURCE_DIR%\build-x64"
set "LOG_FILE=%ROOT_DIR%\build_output.log"
set "SETUP_LOG=%ROOT_DIR%\build_setup.log"
set "CONFIGURE_LOG=%ROOT_DIR%\build_configure.log"
set "BUILD_LOG=%ROOT_DIR%\build_compile.log"
set "VS_INSTALL_PATH="

> "%LOG_FILE%" echo Starting build at %date% %time%
> "%SETUP_LOG%" echo === MSVC environment setup log ===
> "%CONFIGURE_LOG%" echo === CMake configure log ===
> "%BUILD_LOG%" echo === Build log ===

echo.
echo [1/4] Cleaning up leftover processes...
>> "%LOG_FILE%" echo === Killing leftover processes ===

taskkill /f /im VoiceStick.exe /t >> "%LOG_FILE%" 2>&1
if not errorlevel 1 echo   - Terminated running VoiceStick.exe
taskkill /f /im ninja.exe /t >> "%LOG_FILE%" 2>&1
taskkill /f /im cmake.exe /t >> "%LOG_FILE%" 2>&1
taskkill /f /im cl.exe /t >> "%LOG_FILE%" 2>&1
taskkill /f /im link.exe /t >> "%LOG_FILE%" 2>&1
timeout /t 1 /nobreak > nul 2>&1

echo.
echo [2/4] Cleaning previous build output...
>> "%LOG_FILE%" echo === Cleaning build directory ===

if exist "%BUILD_DIR%\VoiceStick.exe" del /f /q "%BUILD_DIR%\VoiceStick.exe" >> "%LOG_FILE%" 2>&1
if exist "%BUILD_DIR%" (
    rd /s /q "%BUILD_DIR%" >> "%LOG_FILE%" 2>&1
    if errorlevel 1 (
        echo   Warning: failed to fully clean build directory
        echo   Some files may still be locked, trying a fresh configure anyway
    ) else (
        echo   - Build directory cleaned
    )
)

del /f /q "%ROOT_DIR%\build_output.log.lock" > nul 2>&1

echo.
echo [3/4] Setting up MSVC build environment...
>> "%LOG_FILE%" echo === Setting up MSVC environment ===

REM 搜索 VS 2022（17.x）与 VS 18（预览版）的 Community/BuildTools/Professional/Enterprise
REM 编辑；同时支持常见安装根目录（C:\Program Files、C:\Program Files (x86)、D:\Microsoft Visual Studio）。
for %%P in (
    "C:\Program Files\Microsoft Visual Studio\2022\Community"
    "C:\Program Files\Microsoft Visual Studio\2022\BuildTools"
    "C:\Program Files\Microsoft Visual Studio\2022\Professional"
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\Community"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\Professional"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\Enterprise"
    "D:\Microsoft Visual Studio\18\Community"
    "D:\Microsoft Visual Studio\18\BuildTools"
    "D:\Microsoft Visual Studio\18\Professional"
    "D:\Microsoft Visual Studio\18\Enterprise"
    "D:\Microsoft Visual Studio\2022\Community"
    "D:\Microsoft Visual Studio\2022\BuildTools"
    "D:\Microsoft Visual Studio\2022\Professional"
    "D:\Microsoft Visual Studio\2022\Enterprise"
) do (
    if not defined VS_INSTALL_PATH if exist "%%~P\VC\Auxiliary\Build\vcvars64.bat" (
        set "VS_INSTALL_PATH=%%~P"
    )
)

if not defined VS_INSTALL_PATH (
    echo ERROR: Visual Studio 2022/18 not found
    >> "%LOG_FILE%" echo ERROR: Visual Studio 2022/18 not found
    exit /b 1
)

echo   - Using Visual Studio from: %VS_INSTALL_PATH%
call "%VS_INSTALL_PATH%\VC\Auxiliary\Build\vcvars64.bat" >> "%SETUP_LOG%" 2>&1
if errorlevel 1 (
    echo ERROR: Failed to setup MSVC environment
    echo See build_setup.log for details
    exit /b 1
)

REM ---------------------------------------------------------------------------
REM Ensure cmake/ninja are reachable: vcvars64 只在 VS 装了「C++ CMake 工具」组件
REM 时才提供 cmake/ninja；多 VS 共存的机器上搜索顺序选中的版本可能没装该组件
REM （本机 Community 在前且无该组件，2026-12-17 实测）。逐个已知安装位置探测
REM 后 prepend 到 PATH，避免直接报 "cmake 不是内部或外部命令"。
REM ---------------------------------------------------------------------------
set "CMAKE_BIN_DIR="
set "NINJA_BIN_DIR="
where cmake >nul 2>&1 || for %%P in (
    "%VS_INSTALL_PATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
    "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
    "C:\Program Files\CMake\bin"
    "C:\Program Files (x86)\CMake\bin"
) do if not defined CMAKE_BIN_DIR if exist "%%~P\cmake.exe" set "CMAKE_BIN_DIR=%%~P"
if not defined CMAKE_BIN_DIR for /d %%D in ("C:\Espressif\tools\cmake\*") do if exist "%%~D\bin\cmake.exe" set "CMAKE_BIN_DIR=%%~D\bin"
if defined CMAKE_BIN_DIR set "PATH=%CMAKE_BIN_DIR%;%PATH%"

where ninja >nul 2>&1 || for %%P in (
    "%VS_INSTALL_PATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
    "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
) do if not defined NINJA_BIN_DIR if exist "%%~P\ninja.exe" set "NINJA_BIN_DIR=%%~P"
if not defined NINJA_BIN_DIR for /d %%D in ("C:\Espressif\tools\ninja\*") do if exist "%%~D\ninja.exe" set "NINJA_BIN_DIR=%%~D"
if defined NINJA_BIN_DIR set "PATH=%NINJA_BIN_DIR%;%PATH%"

if not defined CMAKE_BIN_DIR (
    echo ERROR: cmake not found in vcvars64 environment or any known install location
    >> "%LOG_FILE%" echo ERROR: cmake not found after vcvars64
    exit /b 1
)
if not defined NINJA_BIN_DIR (
    echo ERROR: ninja not found in vcvars64 environment or any known install location
    >> "%LOG_FILE%" echo ERROR: ninja not found after vcvars64
    exit /b 1
)
>> "%LOG_FILE%" echo Using CMake from %CMAKE_BIN_DIR%, Ninja from %NINJA_BIN_DIR%

echo.
REM ---------------------------------------------------------------------------
REM [3.5/4] Ensure the C++/WinRT projection headers (winrt/base.h + Windows.*.h)
REM exist. The Windows SDK's Include\10.0.26100.0\winrt folder only ships the
REM legacy WRL-style headers and lacks winrt/base.h, so a plain vcvars64 build
REM fails with C1083 on winrt/base.h. We generate the full projection from the
REM SDK union metadata via the SDK's cppwinrt.exe. Generation runs once and is
REM cached under desktop\windows\generated_winrt (gitignored, and survives the
REM rd /s /q build-x64 clean below). The dir is prepended to INCLUDE so that
REM <winrt/...> resolves here ahead of the partial SDK winrt folder.
REM ---------------------------------------------------------------------------
echo [3.5/4] Ensuring C++/WinRT projection headers are available...
>> "%LOG_FILE%" echo === C++/WinRT header generation ===
set "GEN_WINRT_DIR=%SOURCE_DIR%\generated_winrt"
if not exist "%GEN_WINRT_DIR%\winrt\base.h" (
    echo   - Generating C++/WinRT headers - winrt/base.h missing from SDK include...
    set "SDK_ROOT="
    for %%D in ("%ProgramFiles(x86)%\Windows Kits\10" "%ProgramFiles%\Windows Kits\10" "D:\Windows Kits\10") do (
        if not defined SDK_ROOT if exist "%%~D\bin\10.0.26100.0\x64\cppwinrt.exe" set "SDK_ROOT=%%~D"
    )
    if not defined SDK_ROOT (
        echo ERROR: cppwinrt.exe not found under any Windows Kits 10.0.26100.0
        >> "%LOG_FILE%" echo ERROR: cppwinrt.exe not found
        exit /b 1
    )
    echo   - Using Windows SDK from: !SDK_ROOT!
    "!SDK_ROOT!\bin\10.0.26100.0\x64\cppwinrt.exe" -in "!SDK_ROOT!\UnionMetadata\10.0.26100.0\Windows.winmd" -ref "!SDK_ROOT!\References\10.0.26100.0" -out "!GEN_WINRT_DIR!" >> "%SETUP_LOG%" 2>&1
    if errorlevel 1 (
        echo ERROR: C++/WinRT header generation failed
        echo See build_setup.log for details
        exit /b 1
    )
    echo   - C++/WinRT headers generated at %GEN_WINRT_DIR%
) else (
    echo   - C++/WinRT headers already present, skipping generation
)
>> "%LOG_FILE%" echo Prepending %GEN_WINRT_DIR% to INCLUDE
set "INCLUDE=%GEN_WINRT_DIR%;%INCLUDE%"

echo.
echo [4/4] Running CMake build...
>> "%CONFIGURE_LOG%" echo.
>> "%CONFIGURE_LOG%" echo === Running CMake configuration ===

REM Extract built-in credentials from local config.toml (same as build-msi.bat).
REM Baked into VoiceStick.exe so the dev build also skips ASR onboarding.
for /f "usebackq tokens=1,* delims==" %%a in (`powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT_DIR%\scripts\extract_builtin_key.ps1"`) do set "%%a=%%b"
if not defined VOICESTICK_BUILTIN_API_KEY (
    echo WARNING: volcengine_api_key not found in config.toml; dev exe will have no built-in ASR key.
) else (
    echo Injecting built-in credentials into VoiceStick.exe
)

REM Detect local WinSparkle source to bypass download (offline/dev builds).
set "WINSPARKLE_CMAKE_ARGS="
for %%P in (
    "%ROOT_DIR%\..\winsparkle"
    "%ROOT_DIR%\..\WinSparkle-0.9.2"
    "%ROOT_DIR%\winsparkle"
    "%ROOT_DIR%\..\WinSparkle-0.9.2\winsparkle"
) do (
    if not defined WINSPARKLE_CMAKE_ARGS if exist "%%~P\include\winsparkle.h" (
        echo   - Using local WinSparkle source: %%~P
        set "WINSPARKLE_CMAKE_ARGS=-DFETCHCONTENT_SOURCE_DIR_WINSPARKLE=%%~P"
    )
)

REM Detect local llama.cpp source to bypass download (offline/dev builds; same
REM pattern as WinSparkle; mirrors FETCHCONTENT_SOURCE_DIR_LLAMA_CPP in CMakeLists).
set "LLAMA_CMAKE_ARGS="
for %%P in (
    "%ROOT_DIR%\..\llama-b10868\llama.cpp-b10868"
    "%ROOT_DIR%\..\llama.cpp-b10868"
    "%ROOT_DIR%\..\llama.cpp"
) do (
    if not defined LLAMA_CMAKE_ARGS if exist "%%~P\CMakeLists.txt" (
        echo   - Using local llama.cpp source: %%~P
        set "LLAMA_CMAKE_ARGS=-DFETCHCONTENT_SOURCE_DIR_LLAMA_CPP=%%~P"
    )
)

cmake -S "%SOURCE_DIR%" -B "%BUILD_DIR%" -G Ninja ^
    %WINSPARKLE_CMAKE_ARGS% ^
    %LLAMA_CMAKE_ARGS% ^
    -DVOICESTICK_BUILTIN_API_KEY="%VOICESTICK_BUILTIN_API_KEY%" ^
    -DVOICESTICK_BUILTIN_TENCENT_SECRET_ID="%VOICESTICK_BUILTIN_TENCENT_SECRET_ID%" ^
    -DVOICESTICK_BUILTIN_TENCENT_SECRET_KEY="%VOICESTICK_BUILTIN_TENCENT_SECRET_KEY%" ^
    -DVOICESTICK_BUILTIN_TENCENT_APPID="%VOICESTICK_BUILTIN_TENCENT_APPID%" ^
    -DVOICESTICK_BUILTIN_LLM_API_KEY="%VOICESTICK_BUILTIN_LLM_API_KEY%" ^
    -DVOICESTICK_BUILTIN_LLM_BASE_URL="%VOICESTICK_BUILTIN_LLM_BASE_URL%" ^
    -DVOICESTICK_BUILTIN_LLM_MODEL="%VOICESTICK_BUILTIN_LLM_MODEL%" >> "%CONFIGURE_LOG%" 2>&1
if errorlevel 1 (
    echo ERROR: CMake configuration failed
    echo.
    echo See build_configure.log for details
    exit /b 1
)

>> "%BUILD_LOG%" echo.
>> "%BUILD_LOG%" echo === Running build ===
cmake --build "%BUILD_DIR%" >> "%BUILD_LOG%" 2>&1
if errorlevel 1 (
    echo ERROR: Build failed
    echo.
    echo See build_compile.log for details
    exit /b 1
)
REM 兜底：VoiceStick.exe 被运行中进程锁定时，链接报 LNK1104 但 cmake --build
REM 实测仍返回 0（2026-11-04 两次「改完却无效」的真凶）。构建日志在本次构建前
REM 已清空，出现 ninja 的 FAILED 标记即判失败。
findstr /C:"FAILED:" "%BUILD_LOG%" >nul 2>&1
if not errorlevel 1 (
    echo ERROR: Build failed ^(link step - see build_compile.log^)
    echo.
    echo See build_compile.log for details
    exit /b 1
)

echo.
echo Build SUCCEEDED - Output: %BUILD_DIR%\VoiceStick.exe
>> "%LOG_FILE%" echo Build SUCCEEDED at %date% %time%
>> "%LOG_FILE%" echo Setup log: %SETUP_LOG%
>> "%LOG_FILE%" echo Configure log: %CONFIGURE_LOG%
>> "%LOG_FILE%" echo Build log: %BUILD_LOG%

endlocal
exit /b 0
