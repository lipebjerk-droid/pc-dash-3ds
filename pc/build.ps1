# Compila o servidor. pc\bin precisa conter o LibreHardwareMonitor.zip (v0.9.6) extraido.
$ErrorActionPreference = 'Stop'
$bin = Join-Path $PSScriptRoot 'bin'
$csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'

& $csc /nologo /target:winexe /platform:x64 /optimize+ "/out:$bin\PcDash.exe" `
    "/r:$bin\LibreHardwareMonitorLib.dll" /r:System.Windows.Forms.dll /r:System.Drawing.dll `
    "$PSScriptRoot\PcDash.cs"
if ($LASTEXITCODE) { throw 'Falha ao compilar PcDash.cs' }

# Mesmos redirecionamentos de versao de DLL do aplicativo original.
Copy-Item "$bin\LibreHardwareMonitor.exe.config" "$bin\PcDash.exe.config" -Force
"OK: $bin\PcDash.exe"
