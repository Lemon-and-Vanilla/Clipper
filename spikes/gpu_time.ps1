# Shows how much of each GPU engine every program uses while the recorder runs in different setups.
param([string[]]$Configs = @('off', '--stage capture', '--stage convert', '--stage encode'), [string]$Load = '2000')
Set-Location C:\Dev\build\m0\bin
$names = @{}; Get-Process | ForEach-Object { $names[[string]$_.Id] = $_.ProcessName }
$seconds = $Configs.Count * 11 + 6
$game = Start-Process .\fake_game.exe -ArgumentList "--mode second --load $Load --seconds $seconds" -PassThru -WindowStyle Hidden -RedirectStandardOutput '..\g.txt'
$names[[string]$game.Id] = 'fake_game'
Start-Sleep 3
foreach ($cfg in $Configs) {
    $rec = $null
    if ($cfg -ne 'off') {
        $rec = Start-Process .\capture_spike.exe -ArgumentList "--exe fake_game.exe --seconds 8 --no-luma --limit-us 12000 $cfg" -PassThru -WindowStyle Hidden -RedirectStandardOutput '..\r.txt'
        $names[[string]$rec.Id] = 'RECORDER'
    }
    Start-Sleep 2
    $sum = @{}
    $samples = Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 5 -ErrorAction SilentlyContinue
    foreach ($set in $samples) { foreach ($c in $set.CounterSamples) {
        if ($c.CookedValue -gt 0 -and $c.InstanceName -match 'pid_(\d+)_.*engtype_(.*)$') {
            $key = "$($names[$Matches[1]]) / $($Matches[2])"; $sum[$key] += $c.CookedValue / $samples.Count
        }
    } }
    "== $cfg"
    $sum.GetEnumerator() | Where-Object Value -gt 0.15 | Sort-Object Value -Descending | Select-Object -First 9 | ForEach-Object { '   {0,6:N2}%  {1}' -f $_.Value, $_.Key }
    if ($rec) { $rec.WaitForExit() } else { Start-Sleep 2 }
}
if (-not $game.HasExited) { $game.WaitForExit() }
