# Cria um atalho do PcDash na pasta Inicializar do Windows. Para desfazer, apague o atalho "PC Dash 3DS" (Win+R, shell:startup).
$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'bin\PcDash.exe'
$link = (New-Object -ComObject WScript.Shell).CreateShortcut((Join-Path ([Environment]::GetFolderPath('Startup')) 'PC Dash 3DS.lnk'))
$link.TargetPath = $exe
$link.WorkingDirectory = Split-Path $exe
$link.Save()
Start-Process $exe
'OK: PC Dash rodando e configurado para iniciar com o Windows.'
