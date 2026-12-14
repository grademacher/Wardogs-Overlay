# Fetch only the Oodle Win64 core library into a UE source tree, instead of
# running Setup.bat (which downloads every engine dependency, ~29 GB for 5.7).
#
#   .\tools\Oodle\fetch-oodle-lib.ps1 -UESource C:\UE-Engine\UnrealEngine-5.7.0-release [-SdkVersion 2.9.14]
#
# Does what Setup.bat (GitDependencies) does for this one file: looks it up in
# Engine\Build\Commit.gitdeps.xml (file -> blob -> pack), downloads that pack
# from the manifest's BaseUrl (Epic's CDN), gunzips it, cuts the blob out at
# the manifest's offset, checks its SHA1 against the manifest, and writes it to
# the path Setup.bat would. Refuses to write anything whose hash doesn't match.
param(
    [Parameter(Mandatory = $true)][string]$UESource,
    [string]$SdkVersion = '2.9.14'
)
$ErrorActionPreference = 'Stop'
$manifestPath = Join-Path $UESource 'Engine\Build\Commit.gitdeps.xml'
if (!(Test-Path -LiteralPath $manifestPath)) { throw "Not found: $manifestPath" }
$name = "Engine/Source/Runtime/OodleDataCompression/Sdks/$SdkVersion/lib/Win64/oo2core_win64.lib"
[xml]$manifest = Get-Content -LiteralPath $manifestPath -Raw
$root = $manifest.DependencyManifest
$file = $root.Files.File | Where-Object { $_.Name -eq $name } | Select-Object -First 1
if (!$file) { throw "$name is not in the manifest (SDK versions: check Engine\Source\Runtime\OodleDataCompression\Sdks)." }
$blob = $root.Blobs.Blob | Where-Object { $_.Hash -eq $file.Hash } | Select-Object -First 1
$pack = $root.Packs.Pack | Where-Object { $_.Hash -eq $blob.PackHash } | Select-Object -First 1
if (!$blob -or !$pack) { throw "Manifest has no blob/pack entry for $name" }
$url = "$($root.BaseUrl)/$($pack.RemotePath)/$($pack.Hash)"
Write-Host "File: $name ($($blob.Size) bytes, SHA1 $($file.Hash))"
Write-Host "Pack: $url ($($pack.CompressedSize) bytes compressed)"

$work = Join-Path $env:TEMP ('oodle-pack-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    $packFile = Join-Path $work 'pack.gz'
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $old = $ProgressPreference; $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest -Uri $url -OutFile $packFile -UseBasicParsing
    $ProgressPreference = $old
    if ((Get-Item -LiteralPath $packFile).Length -ne [long]$pack.CompressedSize) {
        throw "Downloaded pack is $((Get-Item -LiteralPath $packFile).Length) bytes, manifest says $($pack.CompressedSize)"
    }
    $in = [IO.File]::OpenRead($packFile)
    $gz = New-Object IO.Compression.GZipStream($in, [IO.Compression.CompressionMode]::Decompress)
    $buffer = New-Object IO.MemoryStream
    $gz.CopyTo($buffer); $gz.Dispose(); $in.Dispose()
    $bytes = $buffer.ToArray()
    if ($bytes.Length -ne [long]$pack.Size) { throw "Unpacked pack is $($bytes.Length) bytes, manifest says $($pack.Size)" }
    $offset = [int]$blob.PackOffset; $size = [int]$blob.Size
    $data = New-Object byte[] $size
    [Array]::Copy($bytes, $offset, $data, 0, $size)
    $sha1 = [Security.Cryptography.SHA1]::Create()
    $hash = ([BitConverter]::ToString($sha1.ComputeHash($data)) -replace '-', '').ToLowerInvariant()
    if ($hash -ne $file.Hash.ToLowerInvariant()) { throw "SHA1 mismatch: got $hash, manifest says $($file.Hash). Nothing written." }
    $dest = Join-Path $UESource ($name -replace '/', '\')
    New-Item -ItemType Directory -Force -Path (Split-Path $dest) | Out-Null
    [IO.File]::WriteAllBytes($dest, $data)
    Write-Host "SHA1 OK; wrote $dest"
} finally {
    Remove-Item -Recurse -Force -LiteralPath $work -ErrorAction SilentlyContinue
}
