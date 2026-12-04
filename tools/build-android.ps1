[CmdletBinding()]
param([string]$Qt = 'C:\Qt\6.11.0', [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
      [string]$Jdk = $env:JAVA_HOME, [string]$NdkVersion = '26.3.11579264')
$ErrorActionPreference = 'Stop'
if (-not $Jdk) { throw 'Set JAVA_HOME to a JDK 17+ installation.' }
$root = Split-Path -Parent $PSScriptRoot
# androiddeployqt overlays Java sources and resources. A new release must not inherit removed files.
$versionLine = Select-String -LiteralPath "$root\client-qt\CMakeLists.txt" -Pattern '^set\(UMP_VERSION_NAME "([^"]+)"\)$'
if (!$versionLine) { throw 'Android release version is missing.' }
$version = $versionLine.Matches[0].Groups[1].Value
$variants = @(
    @{ Suffix = ''; Abis = 'armeabi-v7a;arm64-v8a;x86_64'; Asset = 'UmediaPlus-TV.apk' }
    @{ Suffix = '-armv7'; Abis = 'armeabi-v7a'; Asset = 'UmediaPlus-TV-armv7.apk' }
)
$tools = Join-Path (Split-Path -Parent $Qt) 'Tools'
$env:PATH = "$tools\Ninja;$tools\CMake_64\bin;$Jdk\bin;$env:PATH"
$env:JAVA_HOME = $Jdk
$env:ANDROID_SDK_ROOT = $Sdk
$env:ANDROID_NDK_ROOT = Join-Path $Sdk "ndk\$NdkVersion"
python "$PSScriptRoot\android-deps.py"
if ($LASTEXITCODE) { throw 'Dependency download failed.' }
$buildTools = Get-ChildItem -LiteralPath "$Sdk\build-tools" -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' -and (Test-Path -LiteralPath "$($_.FullName)\aapt.exe") } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$buildTools) { throw 'Android SDK build tools with aapt.exe are required.' }
$aapt = Join-Path $buildTools.FullName 'aapt.exe'

# Keep Gradle from holding the redirected output handles after the APK is ready.
$previousGradleOptions = $env:GRADLE_OPTS
try {
    $env:GRADLE_OPTS = "$previousGradleOptions -Dorg.gradle.daemon=false".Trim()
    foreach ($variant in $variants) {
        $build = Join-Path $root "build-tv-$version$($variant.Suffix)"
        cmake -S "$root\client-qt" -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
            "-DCMAKE_TOOLCHAIN_FILE=$Qt\android_armv7\lib\cmake\Qt6\qt.toolchain.cmake" "-DQT_HOST_PATH=$Qt\mingw_64" `
            "-DANDROID_SDK_ROOT=$Sdk" "-DANDROID_NDK_ROOT=$env:ANDROID_NDK_ROOT" '-DANDROID_ABI=armeabi-v7a' `
            "-DQT_ANDROID_ABIS=$($variant.Abis)"
        if ($LASTEXITCODE) { throw "CMake configure failed for $($variant.Asset)." }
        cmake --build $build --target apk --parallel 5
        if ($LASTEXITCODE) { throw "APK build failed for $($variant.Asset)." }

        $apk = Join-Path $build 'android-build\build\outputs\apk\release\android-build-release-unsigned.apk'
        python "$PSScriptRoot\check-apk-permissions.py" --aapt $aapt $apk
        if ($LASTEXITCODE) { throw "Public APK manifest check failed for $($variant.Asset)." }
        $badging = & $aapt dump badging $apk
        if ($LASTEXITCODE) { throw "Could not read APK metadata for $($variant.Asset)." }
        $nativeCode = $badging | Where-Object { $_ -like 'native-code: *' }
        $abis = [regex]::Matches([string]$nativeCode, "'([^']+)'") | ForEach-Object { $_.Groups[1].Value }
        if ((($abis | Sort-Object) -join ';') -ne ((($variant.Abis -split ';') | Sort-Object) -join ';')) {
            throw "Unexpected APK architectures for $($variant.Asset): $nativeCode"
        }
        Write-Host "Unsigned $($variant.Asset): $apk"
    }
} finally {
    $env:GRADLE_OPTS = $previousGradleOptions
}
