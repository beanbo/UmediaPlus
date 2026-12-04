[CmdletBinding()]
param([string]$Qt = 'C:\Qt\6.7.3', [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
      [string]$Jdk = $env:JAVA_HOME, [string]$QtTools = 'C:\Qt\Tools', [string]$NdkVersion = '26.3.11579264', [string]$BuildDirectory)
$ErrorActionPreference = 'Stop'
if (-not $Jdk) { throw 'Set JAVA_HOME to a JDK 17+ installation.' }
$root = Split-Path -Parent $PSScriptRoot
# androiddeployqt overlays Java sources and resources. A new release must not inherit removed files.
$versionLine = Select-String -LiteralPath "$root\client-qt\CMakeLists.txt" -Pattern '^set\(UMP_VERSION_NAME "([^"]+)"\)$'
if (!$versionLine) { throw 'Android release version is missing.' }
$version = $versionLine.Matches[0].Groups[1].Value
if (!$BuildDirectory) {
    $suffix = [guid]::NewGuid().ToString('N').Substring(0,8)
    $BuildDirectory = Join-Path $root "build-tv-android6-$version-$suffix"
}
$build = [IO.Path]::GetFullPath($BuildDirectory)
if (Test-Path -LiteralPath (Join-Path $build 'CMakeCache.txt')) {
    throw 'Choose a new build directory so Qt stages the current sources for every ABI.'
}
$env:PATH = "$QtTools\Ninja;$QtTools\CMake_64\bin;$Jdk\bin;$env:PATH"
$env:JAVA_HOME = $Jdk
$env:ANDROID_SDK_ROOT = $Sdk
$env:ANDROID_NDK_ROOT = Join-Path $Sdk "ndk\$NdkVersion"
python "$PSScriptRoot\android-deps.py"
if ($LASTEXITCODE) { throw 'Dependency download failed.' }
python "$PSScriptRoot\patch-qt-android6.py" --qt $Qt --sdk $Sdk --jdk $Jdk
if ($LASTEXITCODE) { throw 'Qt Android compatibility bridge failed.' }
cmake -S "$root\client-qt" -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
    "-DCMAKE_TOOLCHAIN_FILE=$Qt\android_armv7\lib\cmake\Qt6\qt.toolchain.cmake" "-DQT_HOST_PATH=$Qt\mingw_64" `
    "-DANDROID_SDK_ROOT=$Sdk" "-DANDROID_NDK_ROOT=$env:ANDROID_NDK_ROOT" '-DANDROID_PLATFORM=android-23' '-DANDROID_ABI=armeabi-v7a' `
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
$badging = & "$($buildTools.FullName)\aapt.exe" dump badging $apk
if ($LASTEXITCODE -or "sdkVersion:'23'" -notin $badging) { throw 'Android 6 package must declare minSdk 23.' }
if (!($badging | Select-String -Quiet "^package: name='org\.umediaplus\.tv\.android6' ")) {
    throw 'Android 6 package must have a separate application ID.'
}
Write-Host "Unsigned Android 6 APK: $apk"
