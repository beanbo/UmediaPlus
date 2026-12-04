[CmdletBinding()]
param([string]$Qt = 'C:\Qt\6.11.0', [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
      [string]$Jdk = $env:JAVA_HOME, [string]$NdkVersion = '26.3.11579264')
$ErrorActionPreference = 'Stop'
if (-not $Jdk) { throw 'Set JAVA_HOME to a JDK 17+ installation.' }
$root = Split-Path -Parent $PSScriptRoot
# androiddeployqt overlays Java sources and resources. A new release must not inherit removed files.
$versionLine = Select-String -LiteralPath "$root\client-qt\CMakeLists.txt" -Pattern '^set\(UMP_VERSION_NAME "([^"]+)"\)$'
if (!$versionLine) { throw 'Android release version is missing.' }
$build = Join-Path $root ('build-tv-' + $versionLine.Matches[0].Groups[1].Value)
$tools = Join-Path (Split-Path -Parent $Qt) 'Tools'
$env:PATH = "$tools\Ninja;$tools\CMake_64\bin;$Jdk\bin;$env:PATH"
$env:JAVA_HOME = $Jdk
$env:ANDROID_SDK_ROOT = $Sdk
$env:ANDROID_NDK_ROOT = Join-Path $Sdk "ndk\$NdkVersion"
python "$PSScriptRoot\android-deps.py"
if ($LASTEXITCODE) { throw 'Dependency download failed.' }
cmake -S "$root\client-qt" -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
    "-DCMAKE_TOOLCHAIN_FILE=$Qt\android_armv7\lib\cmake\Qt6\qt.toolchain.cmake" "-DQT_HOST_PATH=$Qt\mingw_64" `
    "-DANDROID_SDK_ROOT=$Sdk" "-DANDROID_NDK_ROOT=$env:ANDROID_NDK_ROOT" '-DANDROID_ABI=armeabi-v7a' `
    '-DQT_ANDROID_ABIS=armeabi-v7a;arm64-v8a;x86_64'
if ($LASTEXITCODE) { throw 'CMake configure failed.' }
# Keep Gradle from holding the redirected output handles after the APK is ready.
$previousGradleOptions = $env:GRADLE_OPTS
try {
    $env:GRADLE_OPTS = "$previousGradleOptions -Dorg.gradle.daemon=false".Trim()
    cmake --build $build --target apk --parallel 5
    if ($LASTEXITCODE) { throw 'APK build failed.' }
} finally {
    $env:GRADLE_OPTS = $previousGradleOptions
}
$apk = Join-Path $build 'android-build\build\outputs\apk\release\android-build-release-unsigned.apk'
$buildTools = Get-ChildItem -LiteralPath "$Sdk\build-tools" -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' -and (Test-Path -LiteralPath "$($_.FullName)\aapt.exe") } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$buildTools) { throw 'Android SDK build tools with aapt.exe are required.' }
python "$PSScriptRoot\check-apk-permissions.py" --aapt "$($buildTools.FullName)\aapt.exe" $apk
if ($LASTEXITCODE) { throw 'Public APK manifest check failed.' }
Write-Host "Unsigned APK: $apk"
