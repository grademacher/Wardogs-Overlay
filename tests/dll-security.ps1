param([switch]$LoadVerifiedRuntime)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$binary = Join-Path $projectRoot 'bin\WardogsLite.exe'
if (!(Test-Path -LiteralPath $binary)) { throw 'Build the development copy before running DLL security tests.' }
$testRoot = Join-Path $projectRoot ('.test-output\dll-security-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRoot | Out-Null
$dependencies = @('vcruntime140.dll','FTD3XXWU.dll','FTD3XX.dll','leechcore.dll','vmm.dll')

function New-Case([string]$Name) {
    $directory = Join-Path $testRoot $Name
    New-Item -ItemType Directory -Path $directory | Out-Null
    Copy-Item -LiteralPath $binary -Destination $directory
    foreach ($name in $dependencies) { Copy-Item -LiteralPath (Join-Path $projectRoot ('bin\' + $name)) -Destination $directory }
    return $directory
}
function Invoke-Case([string]$Directory, [bool]$Success, [string]$Expected, [string]$Argument = '--verify-runtime') {
    $result = Start-Process -FilePath (Join-Path $Directory 'WardogsLite.exe') -ArgumentList $Argument -WorkingDirectory $testRoot -WindowStyle Hidden -Wait -PassThru -RedirectStandardOutput (Join-Path $Directory 'stdout.txt') -RedirectStandardError (Join-Path $Directory 'stderr.txt')
    $output = Get-Content -LiteralPath (Join-Path $Directory 'stdout.txt') -Raw
    if (($result.ExitCode -eq 0) -ne $Success -or !$output -or !$output.Contains($Expected)) {
        throw "Unexpected result in $Directory (exit $($result.ExitCode)): $output"
    }
    Write-Host "PASS: $(Split-Path $Directory -Leaf)"
}

$clean = New-Case 'reviewed-files'
Invoke-Case $clean $true 'no bundled DLLs loaded'
foreach ($name in $dependencies) {
    $missing = New-Case ('missing-' + $name)
    Remove-Item -LiteralPath (Join-Path $missing $name)
    Invoke-Case $missing $false ($name + ': missing, inaccessible')

    $modified = New-Case ('modified-' + $name)
    $file = Join-Path $modified $name
    $bytes = [IO.File]::ReadAllBytes($file)
    $bytes[$bytes.Length - 1] = $bytes[$bytes.Length - 1] -bxor 1
    [IO.File]::WriteAllBytes($file,$bytes)
    Invoke-Case $modified $false ($name + ': SHA-256 mismatch')
}
$locked = New-Case 'open-for-writing'
$held = [IO.File]::Open((Join-Path $locked 'vmm.dll'),[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::ReadWrite)
try { Invoke-Case $locked $false 'vmm.dll: missing, inaccessible' } finally { $held.Dispose() }

# This optional test executes the verified DLLs but does not initialize DMA.
if ($LoadVerifiedRuntime) { Invoke-Case $clean $true 'Runtime passed; DMA not opened.' '--check-runtime' }
Write-Host "Test logs and isolated copies retained in $testRoot"
