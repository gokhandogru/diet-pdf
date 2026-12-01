[CmdletBinding()]
param([switch]$SkipCompile, [string]$BinaryDirectory = '', [string]$ResultDirectory = '')
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
$output = if ($BinaryDirectory) { $BinaryDirectory } else { Join-Path $root 'build\Release' }
$objects = Join-Path $root 'build\obj\Tests'
$results = if ($ResultDirectory) { $ResultDirectory } else { Join-Path $PSScriptRoot 'results' }
New-Item -ItemType Directory -Force -Path $objects,$output,$results | Out-Null
if (-not $SkipCompile) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    $arguments = @('/nologo','/std:c++20','/utf-8','/EHsc','/O2','/MT','/W4','/DNDEBUG','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/D_WIN32_WINNT=0x0A00',
        '/I',(Join-Path $root 'src'),'/I',(Join-Path $root 'third_party\pdfium\include'),('/Fo'+$objects+'\'),('/Fe'+(Join-Path $output 'backend_test.exe')),
        (Join-Path $PSScriptRoot 'backend_test.cpp'),(Join-Path $root 'src\pdf_backend.cpp'),'/link','/SUBSYSTEM:CONSOLE,10.00','/DYNAMICBASE','/NXCOMPAT',
        ('/LIBPATH:'+(Join-Path $root 'third_party\pdfium\lib')),'pdfium.dll.lib','user32.lib','gdi32.lib','advapi32.lib','userenv.lib','ole32.lib')
    & cl.exe @arguments
    if ($LASTEXITCODE -ne 0) { throw 'Backend test compilation failed.' }
    Copy-Item -LiteralPath (Join-Path $root 'third_party\pdfium\bin\pdfium.dll') -Destination $output -Force
}
$before = @{}
Get-ChildItem (Join-Path $PSScriptRoot 'fixtures') -Filter '*.pdf' | ForEach-Object { $before[$_.FullName] = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
& (Join-Path $output 'backend_test.exe') (Join-Path $PSScriptRoot 'fixtures') $results 2>&1 | Tee-Object -FilePath (Join-Path $results 'backend-tests.txt')
$code = $LASTEXITCODE
foreach ($file in $before.Keys) { if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $before[$file]) { throw "Source PDF changed: $file" } }
Write-Output 'Source PDF hashes unchanged.'
if ($code -ne 0) { throw "Backend integration tests failed ($code)." }
