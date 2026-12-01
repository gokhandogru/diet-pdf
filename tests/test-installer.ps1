[CmdletBinding()]
param([switch]$LeaveInstalled, [switch]$ResumeControlledInstall)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
$installer = Join-Path $root 'dist\DietPdf-Setup.exe'
$target = [System.IO.Path]::GetFullPath((Join-Path $root 'build\installed-validation'))
$workspacePrefix = [System.IO.Path]::GetFullPath($root).TrimEnd('\') + '\'
if (-not $target.StartsWith($workspacePrefix, [StringComparison]::OrdinalIgnoreCase)) { throw 'Validation installation path is outside the project.' }
$results = Join-Path $PSScriptRoot 'installer-results'
New-Item -ItemType Directory -Force -Path $results | Out-Null
$regRoot = 'HKCU:\Software\TinyPdf'
$uninstallKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{50ABF855-626B-4A66-ACBC-3C29144A029A}_is1'
if($ResumeControlledInstall) {
    if(-not (Test-Path $regRoot) -or -not (Test-Path $uninstallKey) -or (Get-ItemPropertyValue $regRoot 'InstallPath') -ne $target) {
        throw 'Only the known project validation installation can be resumed.'
    }
} else {
    if ((Test-Path $regRoot) -or (Test-Path $uninstallKey)) { throw 'A Diet PDF installation already exists. This test will not overwrite it.' }
    if (Test-Path -LiteralPath $target) { throw 'The validation target already exists; choose an empty controlled session.' }
}
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'Diet PDF.lnk'
$legacyShortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'Tiny PDF Reader.lnk'
if (-not $ResumeControlledInstall -and ((Test-Path -LiteralPath $shortcut) -or (Test-Path -LiteralPath $legacyShortcut))) { throw 'An existing reader Start menu shortcut is outside this controlled test.' }
$packageMetadata=Get-Content -Raw -LiteralPath (Join-Path $root 'dist\installer-manifest.json') | ConvertFrom-Json

function DefaultSnapshot {
    $values = [ordered]@{ProgId=$null;Hash=$null;ClassesDefault=$null}
    $choice='HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.pdf\UserChoice'
    if(Test-Path $choice) { $key=Get-Item $choice; $values.ProgId=$key.GetValue('ProgId',$null);$values.Hash=$key.GetValue('Hash',$null) }
    $classes='HKCU:\Software\Classes\.pdf'
    if(Test-Path $classes) { $values.ClassesDefault=(Get-Item $classes).GetValue('',$null) }
    return ($values | ConvertTo-Json -Depth 4 -Compress)
}
function RunInstaller([string]$LogName) {
    $args=@('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',('/DIR="'+$target+'"'),('/LOG="'+(Join-Path $results $LogName)+'"'))
    $p=Start-Process -FilePath $installer -ArgumentList $args -WindowStyle Hidden -Wait -PassThru
    if($p.ExitCode -ne 0) { throw "Installer exit code $($p.ExitCode)" }
}
function Assert([bool]$Condition,[string]$Message) {
    if(-not $Condition) { throw "FAIL: $Message" }
    Write-Output "PASS $Message"
}
if(-not ('TinyPdfInstallerTest.Profile' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace TinyPdfInstallerTest {
    public static class Profile {
        [DllImport("userenv.dll", CharSet=CharSet.Unicode)]
        public static extern int CreateAppContainerProfile(string name, string display, string description, IntPtr capabilities, uint count, out IntPtr sid);
        [DllImport("userenv.dll", CharSet=CharSet.Unicode)]
        public static extern int DeriveAppContainerSidFromAppContainerName(string name, out IntPtr sid);
        [DllImport("userenv.dll", CharSet=CharSet.Unicode)]
        public static extern int GetAppContainerFolderPath(string sid, out IntPtr path);
        [DllImport("advapi32.dll")] public static extern IntPtr FreeSid(IntPtr sid);
    }
}
'@
}
function CreateProfileForCleanupTest {
    $sid=[IntPtr]::Zero
    $hr=[TinyPdfInstallerTest.Profile]::CreateAppContainerProfile('TinyPdf.Reader','Diet PDF','Read-only PDF rendering worker',[IntPtr]::Zero,0,[ref]$sid)
    if($hr -eq -2147024713) { $hr=[TinyPdfInstallerTest.Profile]::DeriveAppContainerSidFromAppContainerName('TinyPdf.Reader',[ref]$sid) }
    if($hr -lt 0) { throw "Could not prepare the owned AppContainer profile for cleanup testing: $hr" }
    try { $sidText=[Security.Principal.SecurityIdentifier]::new($sid).Value } finally { [void][TinyPdfInstallerTest.Profile]::FreeSid($sid) }
    $folderPointer=[IntPtr]::Zero
    $hr=[TinyPdfInstallerTest.Profile]::GetAppContainerFolderPath($sidText,[ref]$folderPointer)
    if($hr -lt 0) { throw "Could not read the owned AppContainer profile folder: $hr" }
    try { $folder=[Runtime.InteropServices.Marshal]::PtrToStringUni($folderPointer) } finally { [Runtime.InteropServices.Marshal]::FreeCoTaskMem($folderPointer) }
    return @{mapping=('HKCU:\Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\AppContainer\Mappings\'+$sidText);folder=$folder}
}

$before=DefaultSnapshot
RunInstaller 'install.log'
Assert (Test-Path -LiteralPath (Join-Path $target 'DietPdf.exe')) 'application file installed'
Assert (Test-Path -LiteralPath (Join-Path $target 'pdfium.dll')) 'renderer bundled offline'
Assert (Test-Path -LiteralPath (Join-Path $target 'licenses')) 'third-party notices installed'
Assert (Test-Path -LiteralPath $shortcut) 'Start menu shortcut created'
Assert (-not (Test-Path -LiteralPath $legacyShortcut)) 'legacy Start menu shortcut absent'
Assert (-not (Test-Path -LiteralPath (Join-Path $target 'TinyPdf.exe'))) 'legacy executable absent'
Assert (-not (Test-Path 'HKCU:\Software\Classes\Applications\TinyPdf.exe')) 'legacy application registration absent'
Assert (-not ((Get-Item 'HKCU:\Software\RegisteredApplications').GetValueNames() -contains 'Tiny PDF Reader')) 'legacy public registration absent'
Assert ((Get-ItemPropertyValue $regRoot 'InstallPath') -eq $target) 'per-user installation registered'
Assert ((Get-ItemPropertyValue 'HKCU:\Software\TinyPdf\Capabilities' 'ApplicationName') -eq 'Diet PDF') 'new public application name registered'
Assert ((Get-ItemPropertyValue 'HKCU:\Software\TinyPdf\Capabilities\FileAssociations' '.pdf') -eq 'TinyPdf.Document') 'PDF capability registered'
Assert ((Get-Item 'HKCU:\Software\Classes\TinyPdf.Document\shell\open\command').GetValue('') -eq ('"'+(Join-Path $target 'DietPdf.exe')+'" "%1"')) 'stable PDF ProgID opens renamed executable'
Assert ((Get-Item 'HKCU:\Software\Classes\.pdf\OpenWithProgids').GetValueNames() -contains 'TinyPdf.Document') 'Open with choice registered'
Assert ((DefaultSnapshot) -eq $before) 'default PDF association unchanged after install'
$sourceHash=$packageMetadata.applicationSha256
Assert ((Get-FileHash (Join-Path $target 'DietPdf.exe') -Algorithm SHA256).Hash -eq $sourceHash) 'installed binary matches packaged application hash'

RunInstaller 'upgrade.log'
Assert ((DefaultSnapshot) -eq $before) 'default PDF association unchanged after upgrade'
Assert ((Get-FileHash (Join-Path $target 'DietPdf.exe') -Algorithm SHA256).Hash -eq $sourceHash) 'upgrade preserves the correct binary'
$profile=CreateProfileForCleanupTest
Assert (Test-Path -LiteralPath $profile.folder) 'owned sandbox profile exists before cleanup test'
$footprint=(Get-ChildItem -LiteralPath $target -Recurse -File | Measure-Object Length -Sum).Sum
$uninstaller=Get-ChildItem -LiteralPath $target -Filter 'unins*.exe' | Select-Object -First 1
if(-not $uninstaller) { throw 'No uninstaller found.' }
$p=Start-Process -FilePath $uninstaller.FullName -ArgumentList @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',('/LOG="'+(Join-Path $results 'uninstall.log')+'"')) -WindowStyle Hidden -Wait -PassThru
Assert ($p.ExitCode -eq 0) 'uninstaller completed'
Assert (-not (Test-Path -LiteralPath (Join-Path $target 'DietPdf.exe'))) 'application file removed'
Assert (-not (Test-Path -LiteralPath $shortcut)) 'Start menu shortcut removed'
Assert (-not (Test-Path $regRoot)) 'owned capabilities removed'
Assert (-not (Test-Path 'HKCU:\Software\Classes\TinyPdf.Document')) 'owned ProgID removed'
Assert (-not (Test-Path 'HKCU:\Software\Classes\Applications\DietPdf.exe')) 'owned application registration removed'
Assert (-not (Test-Path $uninstallKey)) 'uninstall registration removed'
Assert (-not ((Get-Item 'HKCU:\Software\RegisteredApplications').GetValueNames() -contains 'Diet PDF')) 'RegisteredApplications entry removed'
$openWith='HKCU:\Software\Classes\.pdf\OpenWithProgids'
Assert ((-not (Test-Path $openWith)) -or (-not ((Get-Item $openWith).GetValueNames() -contains 'TinyPdf.Document'))) 'Open with entry removed'
Assert (-not (Test-Path -LiteralPath $profile.folder)) 'owned sandbox profile folder removed'
Assert (-not (Test-Path -LiteralPath $profile.mapping)) 'owned sandbox profile mapping removed'
Assert ((DefaultSnapshot) -eq $before) 'default PDF association unchanged after removal'

if($LeaveInstalled) {
    RunInstaller 'reinstall.log'
    Assert ((DefaultSnapshot) -eq $before) 'default PDF association unchanged after reinstall'
}
$report=[ordered]@{
    result='passed'
    installerBytes=(Get-Item -LiteralPath $installer).Length
    installedBytes=$footprint
    releaseSha256=$sourceHash.ToLowerInvariant()
    defaultAssociationPreserved=$true
    installedPath=if($LeaveInstalled){$target}else{$null}
    checks=@('offline files','notices','Start menu','per-user capability registration','Open with','unchanged defaults','packaged application hash','upgrade','uninstall','sandbox profile removal') + $(if($LeaveInstalled){@('reinstall')}else{@()})
}
$report | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $results 'summary.json') -Encoding utf8
$report | ConvertTo-Json -Depth 4
