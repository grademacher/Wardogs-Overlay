# Build oo2core_9_win64.dll for MapBake from the Oodle SDK that ships inside
# Unreal Engine 5.7 (Epic's source on GitHub, or a launcher install).
#
#   .\tools\Oodle\build-oodle.ps1 -UESource D:\UnrealEngine
#
# Looks under <UESource>\Engine\Source\Runtime\OodleDataCompression\Sdks\<ver>\
# for the Win64 static library (oo2core_win64.lib) and the header, then links
# them into a DLL that exports only what Oodle.NET/CUE4Parse call:
# OodleLZ_Decompress, OodleLZ_Compress, OodleLZ_GetCompressedBufferSizeNeeded.
# Output: tools\Oodle\bin\oo2core_9_win64.dll (git-ignored; never committed).
# Nothing is downloaded. Check the result with:
#   dotnet tools\MapBake\bin\Release\net10.0\MapBake.dll oodlecheck --oodle tools\Oodle\bin\oo2core_9_win64.dll
param(
    [Parameter(Mandatory = $true)][string]$UESource,
    [string]$OutDir = (Join-Path $PSScriptRoot 'bin')
)
$ErrorActionPreference = 'Stop'

$sdks = Join-Path $UESource 'Engine\Source\Runtime\OodleDataCompression\Sdks'
if (!(Test-Path -LiteralPath $sdks)) {
    throw "Not found: $sdks. Point -UESource at the folder that holds Engine\ (a UE 5.7 source checkout after Setup.bat, or a launcher install)."
}
# Newest SDK version folder that has a Win64 core library.
$lib = Get-ChildItem -LiteralPath $sdks -Recurse -File -Filter 'oo2core*win64*.lib' |
    Where-Object { $_.FullName -notmatch '\\(debug|Debug)\\' -and $_.Name -notmatch 'debug' } |
    Sort-Object FullName -Descending | Select-Object -First 1
if (!$lib) {
    $found = (Get-ChildItem -LiteralPath $sdks -Recurse -File | Select-Object -First 20 | ForEach-Object { $_.FullName.Substring($sdks.Length) }) -join "`n  "
    throw "No oo2core*win64*.lib under $sdks. In a source checkout the libraries arrive with Setup.bat (GitDependencies). Files seen:`n  $found"
}
$sdkRoot = $lib.Directory
while ($sdkRoot -and !(Test-Path (Join-Path $sdkRoot.FullName 'include'))) { $sdkRoot = $sdkRoot.Parent }
if (!$sdkRoot) { throw "No include folder above $($lib.FullName)" }
$include = Join-Path $sdkRoot.FullName 'include'
if (!(Test-Path (Join-Path $include 'oodle2.h'))) { throw "oodle2.h not found in $include" }
Write-Host "Oodle SDK: $($sdkRoot.FullName)"
Write-Host "Library:   $($lib.FullName)"

$locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $locator)) { throw 'Visual Studio C++ build tools not found (vswhere.exe missing).' }
$vs = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (!(Test-Path -LiteralPath $vcvars)) { throw "vcvars64.bat not found under $vs" }

$work = Join-Path $env:TEMP ('oodle-build-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $work, $OutDir | Out-Null
try {
    # The DLL body only has to reference the exports so the linker pulls them
    # from the static library; the .def file names what the DLL exports.
    @'
#include <windows.h>
#include "oodle2.h"
// Referenced so the linker keeps them; exported through oo2core.def.
void* const keep[] = {(void*)&OodleLZ_Decompress, (void*)&OodleLZ_Compress, (void*)&OodleLZ_GetCompressedBufferSizeNeeded};
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) { (void)instance; (void)reason; (void)reserved; return TRUE; }
'@ | Set-Content -Encoding ascii (Join-Path $work 'oodle_dll.c')
    @'
LIBRARY oo2core_9_win64
EXPORTS
    OodleLZ_Decompress
    OodleLZ_Compress
    OodleLZ_GetCompressedBufferSizeNeeded
'@ | Set-Content -Encoding ascii (Join-Path $work 'oo2core.def')

    $dll = Join-Path $OutDir 'oo2core_9_win64.dll'
    $cmd = "call `"$vcvars`" >nul 2>&1 && cd /d `"$work`" && cl /nologo /O2 /MT /LD /I`"$include`" oodle_dll.c `"$($lib.FullName)`" /link /DEF:oo2core.def /OUT:`"$dll`" /NODEFAULTLIB:msvcrt.lib"
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "cl/link failed ($LASTEXITCODE)" }
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $dll).Hash
    Write-Host "Built $dll"
    Write-Host "SHA256 $hash"
    Write-Host "From   $($lib.FullName) (SHA256 $((Get-FileHash -Algorithm SHA256 -LiteralPath $lib.FullName).Hash))"
} finally {
    Remove-Item -Recurse -Force -LiteralPath $work -ErrorAction SilentlyContinue
}
