param(
  [string]$DeployDir = (Join-Path $env:LOCALAPPDATA "Programs\MaodieCursor"),
  [switch]$NoDeploy
)
$ErrorActionPreference = "Stop"
$projDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $projDir "build"
$tmpDir = Join-Path $buildDir "tmp"
New-Item -ItemType Directory -Force -Path $buildDir, $tmpDir | Out-Null

# Locate MSVC vcvars64.bat via vswhere
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -property installationPath
$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
if (!(Test-Path $vcvars)) { throw "Could not find vcvars64.bat at $vcvars" }

# Keep ALL temporary files inside project build\ directory (zero C: / %TEMP% writes)
$bat = Join-Path $buildDir "compile.bat"
@"
@echo off
set TEMP=$tmpDir
set TMP=$tmpDir
call "$vcvars" >nul
if errorlevel 1 exit /b 1
rc.exe /nologo /fo "$buildDir\resource.res" "$projDir\src\resource.rc"
if errorlevel 1 exit /b 1
cl.exe /nologo /std:c++20 /EHsc /O2 /Oi /Ot /GL /fp:fast /MT /utf-8 /W4 /DUNICODE /D_UNICODE /DNDEBUG ^
  /Fo"$buildDir\main.obj" /Fe"$projDir\MaodieCursor.exe" ^
  "$projDir\src\main.cpp" "$buildDir\resource.res" ^
  /link /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /MANIFEST:NO /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /BREPRO winmm.lib
"@ | Set-Content -Path $bat -Encoding ASCII

cmd /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }

$exe = Join-Path $projDir "MaodieCursor.exe"
$info = Get-Item $exe
Write-Host ("Built successfully: {0} ({1:N1} KB)" -f $info.FullName, ($info.Length / 1024.0))

$distDir = Join-Path $projDir "dist"
New-Item -ItemType Directory -Force -Path $distDir | Out-Null
$distExe = Join-Path $distDir "MaodieCursor.exe"
Copy-Item -Path $exe -Destination $distExe -Force
$hash = (Get-FileHash -Path $distExe -Algorithm SHA256).Hash
"$hash  MaodieCursor.exe" | Set-Content -Path (Join-Path $distDir "SHA256.txt") -Encoding ASCII
Write-Host ("Distributable ready: {0} (SHA256: {1})" -f $distExe, $hash)

if (-not $NoDeploy) {
  New-Item -ItemType Directory -Force -Path $DeployDir | Out-Null
  $deployedExe = Join-Path $DeployDir "MaodieCursor.exe"
  Copy-Item -Path $exe -Destination $deployedExe -Force
  Write-Host ("Deployed to: {0}" -f $deployedExe)
}
