[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$projectRoot = $PSScriptRoot
$dependency = Join-Path $projectRoot 'third_party\pdfium'
$output = Join-Path $projectRoot "build\$Configuration"
$objects = Join-Path $projectRoot "build\obj\$Configuration"

if (-not (Test-Path -LiteralPath (Join-Path $dependency 'bin\pdfium.dll'))) {
    throw 'PDFium is missing. Run .\tools\fetch-pdfium.ps1 first.'
}
$dependencyManifest = Get-Content -Raw -LiteralPath (Join-Path $projectRoot 'third_party\pdfium-manifest.json') | ConvertFrom-Json
$dllHash = (Get-FileHash -LiteralPath (Join-Path $dependency 'bin\pdfium.dll') -Algorithm SHA256).Hash.ToLowerInvariant()
if ($dllHash -ne $dependencyManifest.dllSha256) { throw 'PDFium DLL differs from the pinned dependency manifest.' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'Install Visual Studio 2022 Build Tools with Desktop development with C++ and the Windows SDK.'
}
$vsPath = (& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
if (-not $vsPath) { throw 'No x64 MSVC toolchain was found.' }
& (Join-Path $vsPath 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'MSVC environment initialization failed.' }
New-Item -ItemType Directory -Force -Path $output, $objects | Out-Null

$sources = @('src\main.cpp', 'src\pdf_backend.cpp') | ForEach-Object { Join-Path $projectRoot $_ }
foreach ($source in $sources) {
    if (-not (Test-Path -LiteralPath $source)) { throw "Missing source: $source" }
}
$resource = Join-Path $projectRoot 'src\app.rc'
$resourceOutput = Join-Path $objects 'app.res'
if (Test-Path -LiteralPath $resource) {
    # Resource paths are relative to app.rc; use a simple output filename.
    Push-Location $objects
    try {
        & rc.exe /nologo /fo app.res $resource
        if ($LASTEXITCODE -ne 0) { throw "Resource compilation failed ($LASTEXITCODE)." }
    } finally { Pop-Location }
}

$compile = @('/nologo', '/std:c++20', '/utf-8', '/EHsc', '/permissive-', '/Zc:__cplusplus',
    '/W4', '/sdl', '/GS', '/guard:cf', '/DUNICODE', '/D_UNICODE', '/DNOMINMAX',
    '/DWIN32_LEAN_AND_MEAN', '/D_WIN32_WINNT=0x0A00', '/DWINVER=0x0A00',
    '/I', (Join-Path $dependency 'include'), '/I', (Join-Path $projectRoot 'src'))
if ($Configuration -eq 'Release') {
    $compile += @('/O2', '/MT', '/DNDEBUG')
} else {
    $compile += @('/Od', '/Zi', '/MTd', '/D_DEBUG')
}
$compile += @(('/Fo' + $objects + '\'), ('/Fe' + (Join-Path $output 'DietPdf.exe')))
$compile += $sources
if (Test-Path -LiteralPath $resourceOutput) { $compile += $resourceOutput }
$compile += @('/link', '/MANIFEST:NO', '/SUBSYSTEM:WINDOWS,10.00', '/MACHINE:X64', '/DYNAMICBASE',
    '/NXCOMPAT', '/HIGHENTROPYVA', '/guard:cf', '/OPT:REF', '/OPT:ICF',
    ('/LIBPATH:' + (Join-Path $dependency 'lib')), '/DELAYLOAD:pdfium.dll', 'delayimp.lib', 'pdfium.dll.lib',
    'user32.lib', 'gdi32.lib', 'comctl32.lib', 'comdlg32.lib', 'shell32.lib',
    'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'advapi32.lib', 'userenv.lib', 'shlwapi.lib', 'uxtheme.lib', 'dwmapi.lib', 'windowscodecs.lib', 'msimg32.lib')
if ($Configuration -eq 'Debug') { $compile += @('/DEBUG', ('/PDB:' + (Join-Path $objects 'DietPdf.pdb'))) }
& cl.exe @compile
if ($LASTEXITCODE -ne 0) { throw "C++ compilation failed ($LASTEXITCODE)." }

Copy-Item -LiteralPath (Join-Path $dependency 'bin\pdfium.dll') -Destination $output -Force
$licenseOutput = Join-Path $output 'licenses'
New-Item -ItemType Directory -Force -Path $licenseOutput | Out-Null
Copy-Item -Path (Join-Path $dependency 'licenses\*') -Destination $licenseOutput -Force
Copy-Item -LiteralPath (Join-Path $dependency 'LICENSE') -Destination (Join-Path $licenseOutput 'pdfium-binaries.txt') -Force
Copy-Item -LiteralPath (Join-Path $projectRoot 'third_party\pdfium-manifest.json') -Destination $output -Force
Write-Output "Built $(Join-Path $output 'DietPdf.exe')"
Get-ChildItem -LiteralPath $output -File | Select-Object Name, Length
