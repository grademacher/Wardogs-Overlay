# Bakes the grenade-path collision tiles for every world into bin\mapdata.
# Reads the installed game's files read-only; re-run after every game update
# (refresh bin\pak-aes-key.txt and bin\mappings.usmap first).
param(
    [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\Wardogs',
    [string]$World = '',
    [ValidateSet(25, 50)][int]$FineCm = 25,
    [string]$Out = (Join-Path $PSScriptRoot 'bin\mapdata')
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
foreach ($f in 'bin\pak-aes-key.txt', 'bin\mappings.usmap', 'tools\Oodle\bin\oo2core_9_win64.dll') {
    if (-not (Test-Path $f)) { throw "missing $f" }
}
dotnet build tools\MapBake\MapBake.csproj -c Release --nologo -v q
if ($LASTEXITCODE -ne 0) { throw 'MapBake build failed' }
$mb = 'tools\MapBake\bin\Release\net10.0\MapBake.exe'
# One process per world: a world's reading caches take several GB.
$worlds = if ($World) { @($World) } else { @('NorthAmerica', 'Europe', 'Russia', 'Kavkazi') }
$failed = @()
foreach ($w in $worlds) {
    & $mb bake --game $Game --aes bin\pak-aes-key.txt --oodle tools\Oodle\bin\oo2core_9_win64.dll `
        --usmap bin\mappings.usmap --fine-cm $FineCm --out $Out --world $w
    if ($LASTEXITCODE -ne 0) { $failed += "$w (exit $LASTEXITCODE)" }
}
if ($failed) { throw "bake reported problems: $($failed -join ', ')" }
