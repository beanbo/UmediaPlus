[CmdletBinding()]
param([string]$Qt = 'C:\Qt\6.11.0', [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
      [string]$Jdk = $env:JAVA_HOME, [string]$NdkVersion = '26.3.11579264')
$ErrorActionPreference = 'Stop'
if (-not $Jdk) { throw 'Set JAVA_HOME to a JDK 17+ installation.' }
$root = Split-Path -Parent $PSScriptRoot
$tools = Join-Path (Split-Path -Parent $Qt) 'Tools'
$env:PATH = "$tools\Ninja;$tools\CMake_64\bin;$Jdk\bin;$env:PATH"
$env:JAVA_HOME = $Jdk
$env:ANDROID_SDK_ROOT = $Sdk
$env:ANDROID_NDK_ROOT = Join-Path $Sdk "ndk\$NdkVersion"
python "$PSScriptRoot\android-deps.py"
if ($LASTEXITCODE) { throw 'Dependency download failed.' }
cmake -S "$root\client-qt" -B "$root\build-tv" -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
    "-DCMAKE_TOOLCHAIN_FILE=$Qt\android_armv7\lib\cmake\Qt6\qt.toolchain.cmake" "-DQT_HOST_PATH=$Qt\mingw_64" `
    "-DANDROID_SDK_ROOT=$Sdk" "-DANDROID_NDK_ROOT=$env:ANDROID_NDK_ROOT" '-DANDROID_ABI=armeabi-v7a' `
    '-DQT_ANDROID_ABIS=armeabi-v7a;arm64-v8a;x86_64'
if ($LASTEXITCODE) { throw 'CMake configure failed.' }
cmake --build "$root\build-tv" --target apk --parallel 5
if ($LASTEXITCODE) { throw 'APK build failed.' }
Write-Host "Unsigned APK: $root\build-tv\android-build\build\outputs\apk\release\android-build-release-unsigned.apk"
