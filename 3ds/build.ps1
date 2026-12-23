# Gera PCDash.cia. Requer devkitPro (grupo 3ds-dev) e makerom.exe + bannertool.exe em 3ds\tools.
param([string]$DevkitPro = 'C:\devkitPro')
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force build | Out-Null
$ctru = "$DevkitPro\libctru"
$gcc = "$DevkitPro\devkitARM\bin\arm-none-eabi-gcc.exe"
$makerom = '.\tools\makerom.exe'
$bannertool = '.\tools\bannertool.exe'

function Invoke-Tool([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE) { throw "$exe falhou ($LASTEXITCODE)" }
}

Invoke-Tool $gcc @('-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mtp=soft', '-mword-relocations',
    '-O2', '-Wall', '-Wextra', '-ffunction-sections', '-D__3DS__', "-I$ctru\include", 'main.c',
    '-specs=3dsx.specs', '-Wl,--gc-sections', "-L$ctru\lib", '-lcitro2d', '-lcitro3d', '-lctru', '-lm',
    '-o', 'build/pcdash.elf')
Invoke-Tool $bannertool @('makesmdh', '-s', 'PC Dash', '-l', 'PC Dash - sensores do PC', '-p', 'PC Dash',
    '-i', 'meta/icon.png', '-o', 'build/icon.icn')
Invoke-Tool $bannertool @('makebanner', '-i', 'meta/banner.png', '-a', 'meta/audio.wav', '-o', 'build/banner.bnr')
Invoke-Tool $makerom @('-f', 'cia', '-target', 't', '-exefslogo', '-elf', 'build/pcdash.elf', '-rsf', 'app.rsf',
    '-icon', 'build/icon.icn', '-banner', 'build/banner.bnr', '-o', 'PCDash.cia')
# Mesmo app para o Homebrew Launcher (copiar para /3ds no SD), sem instalar.
Invoke-Tool "$DevkitPro\tools\bin\3dsxtool.exe" @('build/pcdash.elf', 'PCDash.3dsx', '--smdh=build/icon.icn')
"OK: $PSScriptRoot\PCDash.cia e PCDash.3dsx"
