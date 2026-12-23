# Builds everything into C:\Dev\build\app (outside the repo on purpose), then runs the automated tests.
param([switch]$NoTests)
$ErrorActionPreference = 'Stop'
$build = 'C:\Dev\build\cmake'
$bin = 'C:\Dev\build\app'
$ffmpeg = (Get-ChildItem 'C:\Dev\build\tools\ffmpeg' -Directory | Select-Object -First 1).FullName

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'The C++ Build Tools are not installed.' }
if (-not $env:VSCMD_VER) {
    $env:PATH += ";$(Split-Path $vswhere)"
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] }
    }
}
cmake -S $PSScriptRoot -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DFFMPEG_DIR=$($ffmpeg -replace '\\','/')" "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$($bin -replace '\\','/')" | Out-Null
if ($LASTEXITCODE) { throw 'CMake configure failed.' }
$log = cmake --build $build
if ($LASTEXITCODE) { $log | Select-String 'error|fatal' | Select-Object -First 30 | ForEach-Object { $_.Line }; throw 'Build failed.' }
$log | Select-String 'warning' | Select-Object -First 20 | ForEach-Object { $_.Line }
Copy-Item "$ffmpeg\bin\*.dll", "$ffmpeg\bin\ffmpeg.exe", "$ffmpeg\bin\ffprobe.exe", 'C:\Dev\build\tools\mpv\mpv.exe' $bin
Copy-Item "$PSScriptRoot\version.txt" $bin
# The notices that must travel with FFmpeg and mpv (see licenses\NOTICES.txt).
New-Item -ItemType Directory -Force "$bin\licenses" | Out-Null
Copy-Item "$PSScriptRoot\licenses\*" "$bin\licenses"
Copy-Item "$ffmpeg\LICENSE.txt" "$bin\licenses\LGPL-3.0.txt"

# The library is C# on the .NET Framework that comes with Windows 11, so there is nothing extra to install.
$csc = "$vs\MSBuild\Current\Bin\Roslyn\csc.exe"
$net = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319"
$refs = "$net\WPF\PresentationCore.dll", "$net\WPF\PresentationFramework.dll", "$net\WPF\WindowsBase.dll", "$net\System.Xaml.dll", "$net\System.Web.Extensions.dll",
    "$net\System.Security.dll", "$net\Microsoft.VisualBasic.dll", "$net\System.Windows.Forms.dll", "$net\WPF\UIAutomationTypes.dll" | ForEach-Object { "/r:$_" }
$src = "$PSScriptRoot\src\library"
& $csc /nologo /target:winexe /platform:x64 /optimize /out:$bin\library.exe $refs "/win32manifest:$src\library.manifest" "/win32icon:$PSScriptRoot\design\icon\clipper.ico" `
    "/res:$build\generated\Lumen.xaml,Lumen.xaml" "/res:$src\Theme.xaml,Theme.xaml" "/res:$src\Window.xaml,Window.xaml" "$src\*.cs"
if ($LASTEXITCODE) { throw 'Building the library failed.' }
& $csc /nologo /out:$bin\librarytests.exe "/r:$net\System.Web.Extensions.dll" "$src\Media.cs" "$src\Mp4.cs" "$PSScriptRoot\tests\LibraryTests.cs"
if ($LASTEXITCODE) { throw 'Building the library tests failed.' }
& $csc /nologo /platform:x64 /out:$bin\libraryui.exe /main:LibraryUi $refs "/r:$net\System.Drawing.dll" "/win32manifest:$src\library.manifest" `
    "/res:$build\generated\Lumen.xaml,Lumen.xaml" "/res:$src\Theme.xaml,Theme.xaml" "/res:$src\Window.xaml,Window.xaml" "$src\*.cs" "$PSScriptRoot\tests\LibraryUi.cs"
if ($LASTEXITCODE) { throw 'Building the library window tests failed.' }
# The installer's code. Without the programs inside it, it is the uninstaller; package.ps1 -Release makes the setup.
$setupArgs = "/r:$net\System.IO.Compression.dll", "/r:$net\System.IO.Compression.FileSystem.dll", "/win32manifest:$PSScriptRoot\src\setup\setup.manifest",
    "/win32icon:$PSScriptRoot\design\icon\clipper.ico", "/res:$build\generated\Lumen.xaml,Lumen.xaml", "/res:$src\Theme.xaml,Theme.xaml", "$PSScriptRoot\src\setup\Setup.cs"
& $csc /nologo /target:winexe /platform:x64 /optimize /out:$bin\uninstall.exe $refs $setupArgs
if ($LASTEXITCODE) { throw 'Building the uninstaller failed.' }
if (-not (Test-Path "$bin\portable")) { New-Item -ItemType File "$bin\portable" | Out-Null }
Write-Output "Built into $bin"
if (-not $NoTests) { & "$bin\tests.exe"; if ($LASTEXITCODE) { throw 'Tests failed.' } }
