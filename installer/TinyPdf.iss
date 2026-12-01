; Offline, current-user installer. No default association is changed.
#ifndef AppVersion
  #define AppVersion "1.0.1"
#endif
#ifndef ProjectRoot
  #define ProjectRoot ".."
#endif

[Setup]
AppId={{50ABF855-626B-4A66-ACBC-3C29144A029A}
AppName=Diet PDF
AppVersion={#AppVersion}
AppVerName=Diet PDF {#AppVersion}
AppPublisher=Diet PDF
DefaultDirName={localappdata}\Programs\Diet PDF
DefaultGroupName=Diet PDF
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible and not arm64
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19045
OutputDir={#ProjectRoot}\dist
OutputBaseFilename=DietPdf-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
SetupIconFile={#ProjectRoot}\src\app.ico
UninstallDisplayIcon={app}\DietPdf.exe
AppMutex=Local\TinyPdf.Reader.Running
CloseApplications=yes
RestartApplications=no
ChangesAssociations=yes
UsePreviousAppDir=yes
VersionInfoVersion={#AppVersion}
VersionInfoDescription=Diet PDF installer
SetupLogging=yes

[Files]
Source: "{#ProjectRoot}\build\Release\DietPdf.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ProjectRoot}\build\Release\pdfium.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ProjectRoot}\build\Release\pdfium-manifest.json"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ProjectRoot}\build\Release\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#ProjectRoot}\docs\READER.md"; DestDir: "{app}"; DestName: "Readme.txt"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\Diet PDF"; Filename: "{app}\DietPdf.exe"; WorkingDir: "{app}"

[InstallDelete]
; Only remove these exact legacy-owned files when upgrading this AppId in place.
Type: files; Name: "{app}\TinyPdf.exe"; Check: IsLegacyUpgrade

[Registry]
Root: HKCU; Subkey: "Software\Classes\Applications\TinyPdf.exe"; ValueType: none; Flags: deletekey; Check: IsLegacyUpgrade
Root: HKCU; Subkey: "Software\RegisteredApplications"; ValueType: none; ValueName: "Tiny PDF Reader"; Flags: deletevalue; Check: IsLegacyUpgrade
Root: HKCU; Subkey: "Software\TinyPdf"; ValueType: string; ValueName: "InstallPath"; ValueData: "{app}"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\TinyPdf\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "Diet PDF"
Root: HKCU; Subkey: "Software\TinyPdf\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "A small PDF reader with scrolling, zoom and text selection."
Root: HKCU; Subkey: "Software\TinyPdf\Capabilities"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: "{app}\DietPdf.exe,0"
Root: HKCU; Subkey: "Software\TinyPdf\Capabilities\FileAssociations"; ValueType: string; ValueName: ".pdf"; ValueData: "TinyPdf.Document"
Root: HKCU; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "Diet PDF"; ValueData: "Software\TinyPdf\Capabilities"; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\TinyPdf.Document"; ValueType: string; ValueData: "PDF document"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\TinyPdf.Document"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "PDF document"
Root: HKCU; Subkey: "Software\Classes\TinyPdf.Document\DefaultIcon"; ValueType: string; ValueData: "{app}\DietPdf.exe,0"
Root: HKCU; Subkey: "Software\Classes\TinyPdf.Document\shell\open\command"; ValueType: string; ValueData: """{app}\DietPdf.exe"" ""%1"""
Root: HKCU; Subkey: "Software\Classes\.pdf\OpenWithProgids"; ValueType: string; ValueName: "TinyPdf.Document"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\Applications\DietPdf.exe"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Diet PDF"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Applications\DietPdf.exe\SupportedTypes"; ValueType: string; ValueName: ".pdf"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\Applications\DietPdf.exe\shell\open\command"; ValueType: string; ValueData: """{app}\DietPdf.exe"" ""%1"""

[Run]
Filename: "{app}\DietPdf.exe"; Description: "Open Diet PDF"; Flags: nowait postinstall skipifsilent unchecked
Filename: "ms-settings:defaultapps"; Description: "Choose your default PDF reader in Windows settings"; Flags: shellexec nowait postinstall skipifsilent unchecked

[UninstallRun]
Filename: "{app}\DietPdf.exe"; Parameters: "--cleanup-profile"; RunOnceId: "RemovePdfSandboxProfile"; Flags: runhidden waituntilterminated

[Code]
var
  LegacyUpgrade: Boolean;
  LegacyShortcutCleanupFailed: Boolean;

function DeleteLegacyShortcutFile(FileName: String): Boolean;
  external 'DeleteFileW@kernel32.dll stdcall';

function IsLegacyUpgrade: Boolean;
begin
  Result := LegacyUpgrade;
end;

procedure RemoveLegacyShortcut;
var
  ShortcutPath: String;
  Attempt, ErrorCode: Integer;
begin
  if not LegacyUpgrade then
    Exit;
  ShortcutPath := ExpandConstant('{userprograms}\Tiny PDF Reader.lnk');
  Log('Checking exact legacy Start menu shortcut: ' + ShortcutPath);
  if not FileExists(ShortcutPath) then begin
    Log('Legacy Start menu shortcut is already absent.');
    Exit;
  end;

  { InstallDelete does not report individual deletion failures. Retry this
    exact owned link after the new executable, link and registry are in place. }
  for Attempt := 1 to 5 do begin
    if DeleteLegacyShortcutFile(ShortcutPath) then begin
      if not FileExists(ShortcutPath) then begin
        Log('Removed legacy Start menu shortcut: ' + ShortcutPath);
        Exit;
      end;
      Log('DeleteFileW succeeded, but the legacy shortcut still exists.');
    end else begin
      { Capture the external call's error before any other operation. }
      ErrorCode := DLLGetLastError;
      if not FileExists(ShortcutPath) then begin
        Log('Legacy Start menu shortcut is now absent.');
        Exit;
      end;
      LogFmt('Legacy shortcut deletion attempt %d failed with Windows error %d: %s', [Attempt, ErrorCode, SysErrorMessage(ErrorCode)]);
    end;
    if Attempt < 5 then
      Sleep(250);
  end;

  LegacyShortcutCleanupFailed := True;
  Log('Legacy shortcut cleanup failed; returning setup exit code 10.');
  SuppressibleMsgBox('Diet PDF was installed, but Windows could not remove the previous Start menu shortcut. Run this installer again to retry.',
    mbError, MB_OK, IDOK);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
    RemoveLegacyShortcut;
end;

function GetCustomSetupExitCode: Integer;
begin
  { Report incomplete cleanup without rolling back a working renamed app. }
  if LegacyShortcutCleanupFailed then
    Result := 10
  else
    Result := 0;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ExistingPath: String;
begin
  Result := '';
  { Snapshot ownership before installation updates either registry key. }
  LegacyUpgrade :=
    RegKeyExists(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{50ABF855-626B-4A66-ACBC-3C29144A029A}_is1') and
    RegQueryStringValue(HKCU, 'Software\TinyPdf', 'InstallPath', ExistingPath);
  if LegacyUpgrade then
    LegacyUpgrade := CompareText(AddBackslash(ExistingPath), AddBackslash(ExpandConstant('{app}'))) = 0;
  if LegacyUpgrade then
    Log('Upgrading the existing reader in place; removing exact legacy executable and public registrations.');
end;
