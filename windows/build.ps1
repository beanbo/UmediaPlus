[CmdletBinding()]
param([string]$ToolRoot = 'C:\Qt\Tools')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $ToolRoot 'mingw1310_64\bin'
$env:PATH = "$bin;$ToolRoot\Ninja;$ToolRoot\CMake_64\bin;$env:PATH"
cmake -S $root -B "$root\build-gateway" -G Ninja -DCMAKE_BUILD_TYPE=Release -DUMP_BUILD_CLIENT=OFF -DUMP_BUILD_TESTS=OFF
if ($LASTEXITCODE) { throw 'CMake configure failed.' }
cmake --build "$root\build-gateway" --target ump_server --parallel 3
if ($LASTEXITCODE) { throw 'Gateway build failed.' }
$out = Join-Path $root 'dist\UmediaPlus-Gateway'
foreach ($name in @('', 'tools','data','licenses','docs')) {
    [IO.Directory]::CreateDirectory((Join-Path $out $name)) | Out-Null
}
$csc = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
$versionLine = Select-String -LiteralPath "$root\client-qt\CMakeLists.txt" -Pattern '^set\(UMP_VERSION_NAME "([0-9]+\.[0-9]+\.[0-9]+)"\)$'
if (!$versionLine) { throw 'Gateway release version is missing.' }
$version = $versionLine.Matches[0].Groups[1].Value
$attributes = "$root\build-gateway\GatewayVersion.cs"
@("using System.Reflection;", "[assembly: AssemblyVersion(`"$version.0`")]", "[assembly: AssemblyFileVersion(`"$version.0`")]") |
    Set-Content -LiteralPath $attributes -Encoding ascii
& $csc /nologo /target:winexe /platform:x64 /codepage:65001 "/out:$out\UmediaGateway.exe" /r:System.Windows.Forms.dll /r:System.Drawing.dll /r:System.Security.dll /r:System.Xml.Linq.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Web.Extensions.dll "$PSScriptRoot\UmediaGateway.cs" "$PSScriptRoot\YouTubeTools.cs" "$PSScriptRoot\GatewayUpdate.cs" $attributes
if ($LASTEXITCODE) { throw 'Windows launcher build failed.' }
Copy-Item -LiteralPath "$root\build-gateway\server\ump_server.exe" -Destination $out
foreach ($dll in @('libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll')) {
    Copy-Item -LiteralPath (Join-Path $bin $dll) -Destination $out
}
Copy-Item -LiteralPath "$root\data\catalog.json","$root\data\catalog_facts.json" -Destination "$out\data"
Copy-Item -LiteralPath "$root\tools\prepare_episode.py","$root\tools\detect_intro.py","$root\tools\detect_credits.py","$root\tools\recognize_song.py" -Destination "$out\tools"
Copy-Item -LiteralPath "$PSScriptRoot\Start-Gateway.cmd","$PSScriptRoot\Enable-Preparation.cmd","$root\LICENSE" -Destination $out
Copy-Item "$root\licenses\*.txt" -Destination "$out\licenses"
Copy-Item "$root\docs\*.md" -Destination "$out\docs"
Copy-Item -LiteralPath "$root\docs\gateway.md" -Destination "$out\START-HERE.txt"
Compress-Archive -LiteralPath $out -DestinationPath "$root\dist\UmediaPlus-Gateway-Windows-x64.zip" -Force
