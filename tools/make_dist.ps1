# Builds the playable release: the game files from the original CD image plus our msvfw32.dll, launcher, settings
# and readme.
# Usage: powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Iso path\to\Multispy.iso]
# Writes dist\Multispy\ and dist\Multispy-Revived.zip. Needs Python 3, 7-Zip and Visual Studio 2022 (C++).
param([string]$Iso = "")
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root "dist"
$game = Join-Path $dist "Multispy"
$zip = Join-Path $dist "Multispy-Revived.zip"
$sevenZip = "$env:ProgramFiles\7-Zip\7z.exe"
if (-not (Test-Path $sevenZip)) { throw "7-Zip not found: $sevenZip" }

& (Join-Path $root "build.bat")
if ($LASTEXITCODE) { throw "build failed" }

Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
$isoArgs = @()
if ($Iso) { $isoArgs += "--iso", $Iso }
python (Join-Path $root "tools\build.py") @isoArgs --out $game
if ($LASTEXITCODE) { throw "tools\build.py failed" }
Copy-Item (Join-Path $root "docs\README-Revived.txt") $game

& $sevenZip a -tzip -mx=7 $zip $game | Out-Null
if ($LASTEXITCODE) { throw "zip failed" }
Write-Output "$zip ($([math]::Round((Get-Item $zip).Length / 1MB)) MB)"
