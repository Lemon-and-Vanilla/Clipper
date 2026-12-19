# Puts a ready-to-use copy in C:\Dev\Clipper. Your settings, favorites and thumbnails there are kept.
# -Release instead makes C:\Dev\build\release\Clipper-Setup.exe, the installer for friends and for updates.
# -ReleaseFolder and -KeyFolder are for trying the release steps without touching the real release or key.
param([string]$To = 'C:\Dev\Clipper', [switch]$Release, [string]$ReleaseFolder = 'C:\Dev\build\release', [string]$KeyFolder = (Join-Path $env:USERPROFILE 'Clipper Key'))
$ErrorActionPreference = 'Stop'
& "$PSScriptRoot\build.ps1"
$bin = 'C:\Dev\build\app'
# What a copy needs. Never the whole build folder: it holds test settings, logs, tests and the "portable" file.
$programs = "$bin\agent.exe", "$bin\recorder.exe", "$bin\library.exe", "$bin\ffmpeg.exe", "$bin\ffprobe.exe", "$bin\mpv.exe", "$bin\*.dll", "$bin\version.txt"

if ($Release) {
    $out = $ReleaseFolder; $files = "$out\files"
    if (Test-Path $out) { Remove-Item -Recurse -Force $out }
    New-Item -ItemType Directory -Force $files, "$files\licenses" | Out-Null
    Copy-Item ($programs + "$bin\uninstall.exe") $files
    Copy-Item "$bin\licenses\*" "$files\licenses"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($files, "$out\Clipper.zip", [IO.Compression.CompressionLevel]::Optimal, $false)
    # The setup is the uninstaller's code with the programs inside it.
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
    $net = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319"
    $refs = "$net\WPF\PresentationCore.dll", "$net\WPF\PresentationFramework.dll", "$net\WPF\WindowsBase.dll", "$net\System.Xaml.dll",
        "$net\System.IO.Compression.dll", "$net\System.IO.Compression.FileSystem.dll" | ForEach-Object { "/r:$_" }
    & "$vs\MSBuild\Current\Bin\Roslyn\csc.exe" /nologo /target:winexe /platform:x64 /optimize "/out:$out\Clipper-Setup.exe" $refs `
        "/win32manifest:$PSScriptRoot\src\setup\setup.manifest" "/win32icon:$PSScriptRoot\design\icon\clipper.ico" "/res:$out\Clipper.zip,Clipper.zip" `
        "/res:C:\Dev\build\cmake\generated\Lumen.xaml,Lumen.xaml" "/res:$PSScriptRoot\src\library\Theme.xaml,Theme.xaml" "$PSScriptRoot\src\setup\Setup.cs"
    if ($LASTEXITCODE) { throw 'Building the setup failed.' }
    # Installed copies only accept an update signed with the owner's key: upload Clipper-Setup.exe.sig next to it.
    & "$PSScriptRoot\signing-key.ps1" -Folder $KeyFolder -Sign "$out\Clipper-Setup.exe" -Version (Get-Content "$bin\version.txt").Trim()
    Write-Output ("Made {0}\Clipper-Setup.exe, version {1} ({2:0} MB). Its GitHub release must be tagged v{1} and carry Clipper-Setup.exe.sig too." -f $out, (Get-Content "$bin\version.txt"), ((Get-Item "$out\Clipper-Setup.exe").Length / 1MB))
    return
}
New-Item -ItemType Directory -Force $To, "$To\licenses" | Out-Null
if (Test-Path "$To\agent.exe") { Start-Process "$To\agent.exe" '--quit' -Wait }
Get-Process library -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$To\library.exe" } | ForEach-Object { [void]$_.CloseMainWindow(); [void]$_.WaitForExit(5000) }
Copy-Item $programs $To -Force
if (-not (Test-Path "$To\portable")) { New-Item -ItemType File "$To\portable" | Out-Null }
Copy-Item "$bin\licenses\*" "$To\licenses"
$mb = (Get-ChildItem $To -File | Measure-Object Length -Sum).Sum / 1MB
Write-Output ("Ready in {0} ({1:0} MB). Start agent.exe to use it." -f $To, $mb)
