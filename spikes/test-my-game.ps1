# Records 15 seconds of whatever game is in front, and checks the result.
param([int]$Delay = 10, [int]$Seconds = 15)
$bin = 'C:\Dev\build\m0\bin'
$stamp = Get-Date -Format 'yyyy-MM-dd HH-mm-ss'
$out = "C:\Dev\build\m0\results\$stamp"
New-Item -ItemType Directory -Force $out | Out-Null

Write-Host ''
Write-Host '  1. Switch to your game now. Be in a match or world, not a menu, with sound playing.' -ForegroundColor Cyan
Write-Host "  2. Recording starts in $Delay seconds and lasts $Seconds seconds."
Write-Host '  3. Talk into your mic. If you can, have a friend talk on Discord too.'
Write-Host '  4. Come back here when you hear two beeps.'
Write-Host ''

$video = Start-Process "$bin\capture_spike.exe" -ArgumentList "--foreground $Delay --seconds $Seconds --out `"$out\clip.mp4`"" -NoNewWindow -PassThru -RedirectStandardOutput "$out\video.txt"
Start-Sleep -Seconds $Delay
& "$bin\audio_spike.exe" --seconds $Seconds --save $out | Out-File "$out\audio.txt" -Encoding utf8
$video.WaitForExit()
[console]::Beep(800, 150); [console]::Beep(1000, 150)

Get-Content "$out\video.txt" | Select-String 'target|exclusive|size:|frames:|delivered|RESULT|FAILED' | ForEach-Object { Write-Host "  $($_.Line)" }
Write-Host ''
Write-Host '  Sound heard (-120 dB means silent):'
$levels = Get-Content "$out\audio.txt" | Select-String '^\S.*\s(-?[\d.]+) dB' | ForEach-Object { $_.Line }
$levels | ForEach-Object { Write-Host "    $_" }
Get-Content "$out\audio.txt" | Select-String '^  mic \d' | ForEach-Object { Write-Host "  $($_.Line)" }
Write-Host ''
Write-Host "  Saved to $out (your video, one sound file per app, and your mic)."
Write-Host '  Tell Claude when you have tested your games.'
