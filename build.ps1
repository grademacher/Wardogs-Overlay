param([switch]$PerformanceTests, [ValidateSet('Auto','v143','v145')][string]$Toolset = 'Auto')
$ErrorActionPreference = 'Stop'
$locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $locator)) { throw 'Install Visual Studio C++ Build Tools (2022 or 2026) and Windows SDK.' }
$builder = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (!$builder) { throw 'MSBuild C++ tools are missing.' }
$installation = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($Toolset -eq 'Auto') {
    foreach ($candidate in @('v145','v143')) {
        $pattern = Join-Path $installation ('MSBuild\Microsoft\VC\*\Platforms\x64\PlatformToolsets\' + $candidate)
        if (Get-Item -Path $pattern -ErrorAction SilentlyContinue) { $Toolset = $candidate; break }
    }
    if ($Toolset -eq 'Auto') { throw 'No supported x64 toolset found. Install v143 or v145.' }
}
$projects = if ($PerformanceTests) { @('tests\performance.vcxproj') } else { @('WardogsLite.vcxproj','WardogsTools.vcxproj') }
Write-Host "Building with $Toolset"
# These builds always rebuild fully; incremental file tracking is unnecessary
# and can fail under restricted filesystem permissions.
foreach ($project in $projects) {
    Write-Host "Building $project"
    & $builder (Join-Path $PSScriptRoot $project) /nologo /t:Rebuild /m:1 /p:Configuration=Release /p:Platform=x64 "/p:PlatformToolset=$Toolset" /p:TrackFileAccess=false /verbosity:minimal
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
exit 0
