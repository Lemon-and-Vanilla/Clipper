# Puts a ready-to-use copy in C:\Dev\Clipper. Your settings, favorites and thumbnails there are kept.
param([string]$To = 'C:\Dev\Clipper')
$ErrorActionPreference = 'Stop'
& "$PSScriptRoot\build.ps1"
$bin = 'C:\Dev\build\app'
New-Item -ItemType Directory -Force $To, "$To\licenses" | Out-Null
if (Test-Path "$To\agent.exe") { Start-Process "$To\agent.exe" '--quit' -Wait }
Get-Process library -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$To\library.exe" } | ForEach-Object { [void]$_.CloseMainWindow(); [void]$_.WaitForExit(5000) }
Copy-Item "$bin\agent.exe", "$bin\recorder.exe", "$bin\library.exe", "$bin\ffmpeg.exe", "$bin\ffprobe.exe", "$bin\mpv.exe", "$bin\*.dll" $To -Force
if (-not (Test-Path "$To\portable")) { New-Item -ItemType File "$To\portable" | Out-Null }
$ffmpeg = (Get-ChildItem 'C:\Dev\build\tools\ffmpeg' -Directory | Select-Object -First 1).FullName
Copy-Item "$ffmpeg\LICENSE*" "$To\licenses" -ErrorAction SilentlyContinue
$mb = (Get-ChildItem $To -File | Measure-Object Length -Sum).Sum / 1MB
Write-Output ("Ready in {0} ({1:0} MB). Start agent.exe to use it." -f $To, $mb)
