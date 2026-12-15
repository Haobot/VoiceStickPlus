@echo off
setlocal enabledelayedexpansion

:: Unsigned MSI build script. Based on build-msi.bat, with all signtool
:: signing and signature verification steps removed. Use this only when the
:: local machine has no code-signing certificate; for official releases use
:: build-msi.bat on the signing machine.

set PROJECT_DIR=%~dp0..
set WINDOWS_DIR=%PROJECT_DIR%\desktop\windows
set BUILD_DIR=%WINDOWS_DIR%\build-msi-x64

set /p VERSION=<"%PROJECT_DIR%\VERSION"

if "%VERSION%"=="" (
    echo ERROR: Could not read version from %PROJECT_DIR%\VERSION
    exit /b 1
)
echo Building VoiceStick v%VERSION% MSI installer (UNSIGNED)...

set VSWHERE="%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist %VSWHERE% (
    for /f "delims=" %%i in ('%VSWHERE% -latest -property installationPath') do set VS_PATH=%%i
)
if not exist "%VS_PATH%\VC\Auxiliary\Build\vcvarsall.bat" (
    if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" (
        set "VS_PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools"
    )
)
if not exist "%VS_PATH%\VC\Auxiliary\Build\vcvarsall.bat" (
    echo ERROR: Could not find vcvarsall.bat. Is Visual Studio installed?
    exit /b 1
)
call "%VS_PATH%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul 2>&1

:: Prepend the C++/WinRT projection headers (desktop\windows\generated_winrt) to INCLUDE.
:: Same reason as build_win.bat: the Windows SDK's Include\<ver>\winrt folder only ships
:: legacy WRL-style headers and lacks winrt/base.h. The headers are generated once by
:: build_win.bat and cached under generated_winrt (gitignored, survives clean).
:: If missing, build would fail with C1083 on winrt/base.h.
set "GEN_WINRT_DIR=%WINDOWS_DIR%\generated_winrt"
if not exist "%GEN_WINRT_DIR%\winrt\base.h" (
    echo WARNING: %GEN_WINRT_DIR%\winrt\base.h not found.
    echo          Run build_win.bat first to generate C++/WinRT projection headers,
    echo          or this build will fail with C1083 on winrt/base.h.
)
set "INCLUDE=%GEN_WINRT_DIR%;%INCLUDE%"

:: Use local WinSparkle source when available to bypass GitHub download
:: (same detection as build_win.bat; GitHub is often unreachable).
set "WINSPARKLE_CMAKE_ARGS="
for %%P in (
    "%PROJECT_DIR%\..\winsparkle"
    "%PROJECT_DIR%\..\WinSparkle-0.9.2"
    "%PROJECT_DIR%\winsparkle"
    "%PROJECT_DIR%\..\WinSparkle-0.9.2\winsparkle"
) do (
    if not defined WINSPARKLE_CMAKE_ARGS if exist "%%~P\include\winsparkle.h" (
        echo   - Using local WinSparkle source: %%~P
        set "WINSPARKLE_CMAKE_ARGS=-DFETCHCONTENT_SOURCE_DIR_WINSPARKLE=%%~P"
    )
)

echo.
echo [1/2] CMake RelWithDebInfo build...
cmake -S "%WINDOWS_DIR%" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo %WINSPARKLE_CMAKE_ARGS%
if errorlevel 1 (
    echo ERROR: CMake configure failed.
    exit /b 1
)

cmake --build "%BUILD_DIR%" --target clean
if errorlevel 1 (
    echo ERROR: CMake clean failed.
    exit /b 1
)

cmake --build "%BUILD_DIR%" --config RelWithDebInfo
if errorlevel 1 (
    echo ERROR: CMake build failed.
    exit /b 1
)

if not exist "%BUILD_DIR%\VoiceStick.exe" (
    echo ERROR: VoiceStick.exe not found in build directory.
    exit /b 1
)
if not exist "%BUILD_DIR%\WinSparkle.dll" (
    echo ERROR: WinSparkle.dll not found in build directory.
    exit /b 1
)
if not exist "%BUILD_DIR%\VoiceStickFlash.exe" (
    echo ERROR: VoiceStickFlash.exe not found in build directory.
    exit /b 1
)
if not exist "%BUILD_DIR%\VoiceStickHidTap.dll" (
    echo ERROR: VoiceStickHidTap.dll not found in build directory.
    exit /b 1
)
if not exist "%BUILD_DIR%\VoiceStickTapInject.exe" (
    echo ERROR: VoiceStickTapInject.exe not found in build directory.
    exit /b 1
)
:: Spectrogram replay page (scripts/e2e_test/spectrogram_server.py). CMake POST_BUILD
:: copies it next to the exe; absent -> the installed "Open Spectrogram" button reports
:: a missing script. Packaged by VoiceStick.wxs (Component SpectrogramServerPy).
if not exist "%BUILD_DIR%\spectrogram_server.py" (
    echo ERROR: spectrogram_server.py not found in build directory.
    exit /b 1
)

echo.
echo Preparing VoiceStickFlash payload (embedded python + esptool)...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0prepare_flash_payload.ps1" -OutputDir "%BUILD_DIR%\flash_payload"
if errorlevel 1 (
    echo ERROR: prepare_flash_payload failed.
    exit /b 1
)

echo.
echo [2/2] Building MSI with WiX (unsigned)...
:: Generate MSI config.template.toml with real test keys so installed users get
:: Volcengine/Tencent/LLM working out of the box. Default source: the local
:: %APPDATA%\VoiceStick\config.toml. Override with VOICESTICK_MSI_CONFIG_SOURCE.
:: Secrets live in the generated build-dir copy only, never committed.
if not defined VOICESTICK_MSI_CONFIG_SOURCE (
    set "VOICESTICK_MSI_CONFIG_SOURCE=%APPDATA%\VoiceStick\config.toml"
)
if not exist "%VOICESTICK_MSI_CONFIG_SOURCE%" (
    echo WARNING: MSI config source not found: %VOICESTICK_MSI_CONFIG_SOURCE%
    echo          Falling back to placeholder template from resources\config.template.toml
) else (
    echo Generating MSI config with test keys from: %VOICESTICK_MSI_CONFIG_SOURCE%
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0generate_msi_config.ps1" ^
        -SourceConfig "%VOICESTICK_MSI_CONFIG_SOURCE%" ^
        -TemplateConfig "%PROJECT_DIR%\desktop\windows\resources\config.template.toml" ^
        -OutputConfig "%BUILD_DIR%\config.template.toml"
    if errorlevel 1 (
        echo ERROR: Failed to generate MSI config from test keys.
        exit /b 1
    )
)
:: Optional: inject a real config (with secrets) via VOICESTICK_CONFIG_TEMPLATE to override the placeholder.
:: Used to distribute a pre-configured MSI to testers; secrets are injected only at local build time, never committed.
:: See Doc/Plan/windows-msi-config-template-seed.md for details.
if defined VOICESTICK_CONFIG_TEMPLATE (
    if exist "%VOICESTICK_CONFIG_TEMPLATE%" (
        echo Injecting config template from: %VOICESTICK_CONFIG_TEMPLATE%
        copy /Y "%VOICESTICK_CONFIG_TEMPLATE%" "%BUILD_DIR%\config.template.toml" >nul
        if errorlevel 1 (
            echo ERROR: Failed to copy VOICESTICK_CONFIG_TEMPLATE to build dir.
            exit /b 1
        )
    ) else (
        echo WARNING: VOICESTICK_CONFIG_TEMPLATE set but not found: %VOICESTICK_CONFIG_TEMPLATE%
        echo          Falling back to placeholder template from resources\config.template.toml
    )
)
if not defined WIX_PATH (
    if exist "%USERPROFILE%\.dotnet\tools\wix.exe" (
        set "WIX_PATH=%USERPROFILE%\.dotnet\tools\wix.exe"
    ) else (
        set WIX_PATH=C:\Program Files\WiX Toolset v6.0\bin\wix.exe
    )
)
if not exist "%WIX_PATH%" (
    echo ERROR: WiX not found at %WIX_PATH%
    exit /b 1
)
:: WiX 4.0 一次构建只产一个 culture（-culture 为单值过滤，多语言 MSI 支持尚未落地），
:: 因此分别产出 zh-CN 与 en-US 两个 MSI，各自语言码（2052 / 1033）正确。
for %%C in (zh-CN en-US) do (
    echo Building %%C MSI...
    "%WIX_PATH%" build "%WINDOWS_DIR%\installer\VoiceStick.wxs" ^
        "%BUILD_DIR%\flash_payload.wxs" ^
        "%WINDOWS_DIR%\installer\%%C.wxl" ^
        -arch x64 ^
        -culture %%C ^
        -ext WixToolset.UI.wixext ^
        -ext WixToolset.Util.wixext ^
        -d ProductVersion=%VERSION% ^
        -d BuildDir=%BUILD_DIR% ^
        -d FlashPayloadDir=%BUILD_DIR%\flash_payload ^
        -d ProjectDir=%PROJECT_DIR% ^
        -o "%BUILD_DIR%\VoiceStick_%VERSION%_%%C.msi"
    if errorlevel 1 (
        echo ERROR: WiX build failed for %%C.
        exit /b 1
    )
)

echo.
echo Success (unsigned):
echo   %BUILD_DIR%\VoiceStick_%VERSION%_zh-CN.msi
echo   %BUILD_DIR%\VoiceStick_%VERSION%_en-US.msi
