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
  /link /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /MANIFEST:NO winmm.lib
"@ | Set-Content -Path $bat -Encoding ASCII

cmd /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }

$exe = Join-Path $projDir "MaodieCursor.exe"
$info = Get-Item $exe
Write-Host ("Built successfully: {0} ({1:N1} KB)" -f $info.FullName, ($info.Length / 1024.0))
