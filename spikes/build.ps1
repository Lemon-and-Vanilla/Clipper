# Builds the milestone 0 test programs into C:\Dev\build\m0\bin (outside the repo on purpose).
$ErrorActionPreference = 'Stop'
$build = 'C:\Dev\build\m0\cmake'
$bin = 'C:\Dev\build\m0\bin'
$ffmpeg = (Get-ChildItem 'C:\Dev\build\tools\ffmpeg' -Directory | Select-Object -First 1).FullName

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'The C++ Build Tools are not installed.' }
$env:PATH += ";$(Split-Path $vswhere)"
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] }
}

cmake -S $PSScriptRoot -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DFFMPEG_DIR=$($ffmpeg -replace '\\','/')" "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$($bin -replace '\\','/')"
if ($LASTEXITCODE) { throw 'CMake configure failed.' }
cmake --build $build
if ($LASTEXITCODE) { throw 'Build failed.' }
Copy-Item "$ffmpeg\bin\avcodec-*.dll", "$ffmpeg\bin\avformat-*.dll", "$ffmpeg\bin\avutil-*.dll", "$ffmpeg\bin\swresample-*.dll" $bin
Write-Output "Built into $bin"
