[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
$downloads = Join-Path $root 'tools\downloads'
$archive = Join-Path $downloads 'innosetup-7.1.1-x64.exe'
$destination = Join-Path $root 'tools\inno-7.1.1'
New-Item -ItemType Directory -Force -Path $downloads | Out-Null
if (-not (Test-Path -LiteralPath $archive)) {
    Invoke-WebRequest -Uri 'https://github.com/jrsoftware/issrc/releases/download/is-7_1_1/innosetup-7.1.1-x64.exe' -OutFile $archive
}
$signature = Get-AuthenticodeSignature -LiteralPath $archive
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne '8A5A6711C3766A6E5FB74F280BA0E3551E719CE94538D901FDBD1F8F9920B3F0') {
    throw 'The downloaded Inno Setup archive differs from the pinned 7.1.1 x64 release.'
}
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notlike '*Pyrsys B.V.*') {
    throw 'The downloaded Inno Setup compiler does not have the expected valid publisher signature.'
}
$arguments = @('/PORTABLE=1','/CURRENTUSER','/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/NOICONS',('/DIR="' + $destination + '"'))
$process = Start-Process -FilePath $archive -ArgumentList $arguments -WindowStyle Hidden -Wait -PassThru
if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath (Join-Path $destination 'ISCC.exe'))) {
    throw "Portable compiler extraction failed ($($process.ExitCode))."
}
Write-Output "Portable compiler ready: $destination"
