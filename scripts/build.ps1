# Builds Sonaris, runs the tests and, with -Installer, produces dist\Sonaris.msi.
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

$localSdk = "$env:LOCALAPPDATA\Programs\dotnet-sdk"
$wix = @((Get-Command wix -ErrorAction SilentlyContinue).Source, "$env:USERPROFILE\.dotnet\tools\wix.exe", "$localSdk\tools\wix.exe") |
    Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $wix) { throw 'WiX 5 not found: dotnet tool install -g wix --version 5.0.2' }
if (-not $env:DOTNET_ROOT -and (Test-Path "$localSdk\dotnet.exe")) { $env:DOTNET_ROOT = $localSdk }

# The license page shows the MIT text and the VB-CABLE notice. RTF is ASCII, so escape the rest.
$text = (Get-Content "$root\LICENSE", "$root\installer\vbcable-notice.txt" -Encoding UTF8) -join "`n"
$body = -join ($text.ToCharArray() | ForEach-Object {
    if ($_ -eq "`n") { "\par`n" }
    elseif ('\{}'.Contains($_)) { "\$_" }
    elseif ([int]$_ -gt 127) { "\u$([int]$_)?" }
    else { $_ }
})
Set-Content "$root\build\license.rtf" "{\rtf1\ansi\deff0{\fonttbl{\f0 Segoe UI;}}\fs18 $body}" -Encoding Ascii

Push-Location $root
try {
    & $wix build installer\sonaris.wxs -arch x64 -culture es-ES `
        -ext WixToolset.UI.wixext -ext WixToolset.Util.wixext -pdbtype none -o dist\Sonaris.msi
    if ($LASTEXITCODE) { throw 'Installer build failed' }
} finally { Pop-Location }
