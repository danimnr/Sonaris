# Builds Sonaris, runs the tests and, with -Installer, produces dist\SonarisSetup.exe.
param([switch]$Installer)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = python -c "import cmake,os;print(os.path.join(cmake.CMAKE_BIN_DIR,'cmake.exe'))" }
$ctest = Join-Path (Split-Path $cmake) 'ctest.exe'

& $cmake -S $root -B "$root\build" -A x64
if ($LASTEXITCODE) { throw 'CMake configure failed' }
& $cmake --build "$root\build" --config Release --parallel
if ($LASTEXITCODE) { throw 'Build failed' }
& $ctest --test-dir "$root\build" -C Release --output-on-failure
if ($LASTEXITCODE) { throw 'Tests failed' }

if (-not $Installer) { return }

# VB-CABLE is not stored in git: fetch the official package, verify it, ship it unmodified.
$url = 'https://download.vb-audio.com/Download_CABLE/VBCABLE_Driver_Pack46.zip'
$sha256 = (Get-Content "$root\installer\vbcable.sha256").Trim()
$cache = "$root\third_party\vbcable"
$zip = "$cache\VBCABLE_Driver_Pack46.zip"
New-Item -ItemType Directory -Force $cache | Out-Null
if (-not (Test-Path $zip)) { Invoke-WebRequest $url -OutFile $zip }
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $sha256) { throw "Unexpected SHA-256 for $zip" }
Remove-Item "$cache\package" -Recurse -Force -ErrorAction SilentlyContinue
Expand-Archive $zip -DestinationPath "$cache\package" -Force

$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found' }
& $iscc "$root\installer\sonaris.iss"
if ($LASTEXITCODE) { throw 'Installer build failed' }
