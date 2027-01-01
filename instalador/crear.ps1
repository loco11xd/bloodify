# Compila BLOODIFY para cualquier PC de 64 bits y la mete en un solo instalador:
#   instalador\salida\BLOODIFY-Instalador.exe
# Necesita `blood` y las herramientas de LLVM (clang, llvm-rc) en el PATH.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$out = Join-Path $PSScriptRoot 'salida'
$version = [regex]::Match((Get-Content "$root\package.blood" -Raw), 'version: "([\d.]+)"').Groups[1].Value
if (!$version) { throw 'package.blood no tiene versión' }
$null = New-Item -ItemType Directory -Force $out
function Invoke-Step([string]$What, [scriptblock]$Do) { & $Do; if ($LASTEXITCODE) { throw "Ha fallado: $What" } }

$cpu = $env:BLOOD_CPU
Push-Location $root
try {
    # Sin esto haría falta un procesador con AVX2.
    $env:BLOOD_CPU = 'generic'
    Invoke-Step 'compilar BLOODIFY' { blood build bloodify.main -o "$out\BLOODIFY.exe" }
} finally { $env:BLOOD_CPU = $cpu; Pop-Location }

Copy-Item "$root\bloodify.ico" $out -Force
$null = New-Item -ItemType Directory -Force "$out\fuentes"
Copy-Item "$root\fuentes\*.ttf" "$out\fuentes" -Force
$notices = "$root\NOTICE.md", "$root\licencias\blood\LICENSE", "$root\licencias\blood\THIRD-PARTY-NOTICES.md", "$root\licencias\blood\UNICODE-LICENSE.txt", "$root\licencias\fuentes\OFL-1.1.txt", "$root\licencias\fuentes\Apache-2.0.txt" | ForEach-Object { [IO.File]::ReadAllText($_) }
[IO.File]::WriteAllText("$out\AVISOS.txt", ($notices -join "`n`n----------`n`n"), (New-Object Text.UTF8Encoding $true))
Copy-Item "$PSScriptRoot\instalador.manifest" $out -Force
Push-Location $out
try {
    $commas = ($version -replace '\.', ',') + ',0'
    Invoke-Step 'reunir los archivos' { llvm-rc /C 65001 /D "VERSION_COMMAS=$commas" /D "VERSION_TEXT=\`"$version\`"" /I $out /FO instalador.res "$PSScriptRoot\instalador.rc" }
    Invoke-Step 'compilar el instalador' { clang -std=c23 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -DCOBJMACROS "-DVERSION=L\`"$version\`"" -fms-runtime-lib=static "$PSScriptRoot\instalador.c" instalador.res -o BLOODIFY-Instalador.exe "-Wl,/subsystem:windows" -luser32 -lshell32 -lole32 -luuid -ladvapi32 -lshlwapi -lcomctl32 }
} finally { Pop-Location }
Get-FileHash "$out\BLOODIFY-Instalador.exe" -Algorithm SHA256 | Select-Object Hash, Path | Format-List
