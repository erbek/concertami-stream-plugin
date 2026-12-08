param(
    [Parameter(Mandatory)][string]$PluginDll,
    [Parameter(Mandatory)][string]$Output,
    [string]$SignerThumbprint,
    [switch]$TestUnsigned
)
$ErrorActionPreference = 'Stop'
if ($TestUnsigned -and $Output -notlike '*-UNSIGNED.msi') {
    throw 'Test installer filename must end in -UNSIGNED.msi'
}
if (!$TestUnsigned -and $SignerThumbprint -notmatch '^[0-9a-fA-F]{40}$') {
    throw 'A trusted Authenticode certificate thumbprint is required.'
}

function Invoke-Checked([string]$Command, [string[]]$Arguments) {
    & $Command @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Command failed ($LASTEXITCODE)" }
}

function Sign-File([string]$Path) {
    Invoke-Checked 'signtool.exe' @('sign', '/sha1', $SignerThumbprint, '/fd', 'SHA256',
        '/tr', 'http://timestamp.digicert.com', '/td', 'SHA256', $Path)
    Invoke-Checked 'signtool.exe' @('verify', '/pa', '/all', '/tw', $Path)
}

$cmake = Get-Content -Raw (Join-Path $PSScriptRoot '..\CMakeLists.txt')
if ($cmake -notmatch 'project\(concertami-stream VERSION (\d+\.\d+\.\d+) ') {
    throw 'ConcertAmi Stream version not found.'
}
$version = $Matches[1]
$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$work = Join-Path ([System.IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path $work | Out-Null
try {
    $payload = Join-Path $work 'concertami-stream.dll'
    Copy-Item -LiteralPath $PluginDll -Destination $payload
    if (!$TestUnsigned) { Sign-File $payload }
    $msi = Join-Path $work 'ConcertAmi-Stream.msi'
    Invoke-Checked 'wix' @('build', '-arch', 'x64', '-d', "Version=$version", '-d',
        "PluginDll=$payload", '-o', $msi, (Join-Path $PSScriptRoot 'windows.wxs'))
    if (!$TestUnsigned) { Sign-File $msi }
    Move-Item -LiteralPath $msi -Destination $outputPath
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
