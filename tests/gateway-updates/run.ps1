[CmdletBinding()]
param([string]$Archive, [switch]$Live)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Archive) { $Archive = Join-Path $root 'dist\UmediaPlus-Gateway-Windows-x64.zip' }
$exe = Join-Path $root 'build-gateway\gateway-update-tests.exe'
$csc = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
& $csc /nologo /target:exe /platform:x64 /codepage:65001 "/out:$exe" /r:System.Security.dll /r:System.Xml.Linq.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Web.Extensions.dll "$root\windows\GatewayUpdate.cs" "$PSScriptRoot\GatewayUpdateTests.cs"
if ($LASTEXITCODE) { throw 'Gateway update test build failed.' }
$archiveArgument = if ($Live) { '--live' } else { $Archive }
& $exe $archiveArgument
if ($LASTEXITCODE) { throw 'Gateway update tests failed.' }
