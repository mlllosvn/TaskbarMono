$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$src  = Join-Path $root 'src\taskbar_mono.cpp'
$out  = Join-Path $root 'TaskbarMono.exe'

$cxx  = 'g++'
$flags = @(
    '-std=c++17', '-O2', '-municode', '-mwindows',
    '-DUNICODE', '-D_UNICODE',
    '-Wall', '-Wextra',
    '-static', '-s'
)
$libs = @(
    '-luiautomationcore', '-lole32', '-loleaut32', '-luuid',
    '-lgdiplus', '-lgdi32', '-luser32', '-lshlwapi', '-lshell32'
)

Write-Host "Compiling $src ..."
& $cxx @flags $src -o $out @libs
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
Write-Host "Built: $out"
