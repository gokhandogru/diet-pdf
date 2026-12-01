[CmdletBinding()]
param([string]$Version = '1.0.1', [switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = $PSScriptRoot
if ($Version -notmatch '^\d+\.\d+\.\d+(\.\d+)?$') { throw 'Version must contain three or four numeric components.' }
if (-not $SkipBuild) { & (Join-Path $root 'build.ps1') -Configuration Release }
$compiler = Join-Path $root 'tools\inno-7.1.1\ISCC.exe'
if (-not (Test-Path -LiteralPath $compiler)) {
    throw 'Portable Inno Setup is missing. Run installer\fetch-compiler.ps1.'
}
& $compiler '/Qp' ('/DAppVersion=' + $Version) ('/DProjectRoot=' + $root) (Join-Path $root 'installer\TinyPdf.iss')
if ($LASTEXITCODE -ne 0) { throw "Installer compiler failed ($LASTEXITCODE)." }
$installer = Get-Item -LiteralPath (Join-Path $root 'dist\DietPdf-Setup.exe')
if ($installer.Length -gt 20000000) { throw "Installer exceeds the agreed 20 MB limit: $($installer.Length) bytes." }
$signature = Get-AuthenticodeSignature -LiteralPath $installer.FullName
$manifest = [ordered]@{
    application = 'Diet PDF'
    version = $Version
    installer = $installer.Name
    bytes = $installer.Length
    sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $installer.FullName).Hash.ToLowerInvariant()
    authenticodeStatus = [string]$signature.Status
    architecture = 'x64 Intel/AMD'
    minimumWindowsBuild = 'Windows 10 22H2 (19045)'
    requiredDownloads = @()
    payload = @('DietPdf.exe','pdfium.dll','pdfium-manifest.json','licenses/','Readme.txt')
    applicationSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root 'build\Release\DietPdf.exe')).Hash.ToLowerInvariant()
    rendererSha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root 'build\Release\pdfium.dll')).Hash.ToLowerInvariant()
}
$manifest | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $root 'dist\installer-manifest.json') -Encoding utf8
$manifest | ConvertTo-Json -Depth 4
