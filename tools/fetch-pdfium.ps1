[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$projectRoot = Split-Path -Parent $PSScriptRoot
$thirdParty = Join-Path $projectRoot 'third_party'
$destination = Join-Path $thirdParty 'pdfium'
$archive = Join-Path $thirdParty 'pdfium-win-x64.tgz'
$expected = '7af887b8d1644395b5b2f536c67e58c8901e6cd5d3ae78b6d1aa94e6cb92017f'
$url = 'https://github.com/bblanchon/pdfium-binaries/releases/download/chromium/8193/pdfium-win-x64.tgz'
New-Item -ItemType Directory -Force -Path $thirdParty, $destination | Out-Null
if (-not (Test-Path -LiteralPath $archive)) { Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $archive }
$actual = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actual -ne $expected) { throw "PDFium archive digest mismatch. Expected $expected, found $actual." }
$entries = & tar.exe -tf $archive
if ($LASTEXITCODE -ne 0) { throw 'Cannot inspect PDFium archive.' }
foreach ($entry in $entries) {
    if ($entry -match '(^[\\/]|^[A-Za-z]:|(^|[\\/])\.\.([\\/]|$))') { throw "Unsafe archive entry: $entry" }
}
& tar.exe -xf $archive -C $destination
if ($LASTEXITCODE -ne 0) { throw 'Cannot extract PDFium archive.' }
Write-Output 'Restored PDFium 160.0.8193.0 (Windows x64, JavaScript and XFA disabled).'
