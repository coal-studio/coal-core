; Coal installer (Inno Setup 6). Built by "Release Coal.bat" / Pack-Coal.ps1, which pass:
;   /DCoalVersion=0.5.1  /DStage=<folder with Coal\ and engine\>  /DOut=<output folder>
; Installs for the current user only (no admin prompt), so updates can install silently.
; Update mode: the app runs the installer with /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /LAUNCH,
; and Coal starts again when it's done.

#ifndef CoalVersion
  #define CoalVersion "0.0.0"
#endif
#ifndef Stage
  #define Stage "..\dist\stage"
#endif
#ifndef Out
  #define Out "..\dist"
#endif

[Setup]
AppId={{6E1B0C4A-3F7D-4C55-9C2E-C0A15D7E0A11}
AppName=Coal
AppVersion={#CoalVersion}
AppVerName=Coal {#CoalVersion}
AppPublisher=Coal
AppPublisherURL=https://coalstudio.gg
AppSupportURL=https://coalstudio.gg/support
VersionInfoVersion={#CoalVersion}
DefaultDirName={localappdata}\Programs\Coal
DisableDirPage=auto
DisableWelcomePage=no
DefaultGroupName=Coal
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#Out}
OutputBaseFilename=Coal-Setup-{#CoalVersion}
SetupIconFile=coal.ico
; "I accept the agreement" page. terms.txt is made from the website's Terms of Service on every release
; (release-tool.mjs terms). Silent updates skip this page: people accepted when they first installed.
LicenseFile=terms.txt
UninstallDisplayIcon={app}\Coal\bin\64bit\obs64.exe
UninstallDisplayName=Coal
Compression=lzma2/max
SolidCompression=yes
LZMANumBlockThreads=4
; Look: Coal's dark charcoal and molten orange (Inno Setup 6.7+)
WizardStyle=modern dark
WizardBackColor=#16120F
WizardImageFile=wizard-164.png,wizard-246.png,wizard-328.png
WizardSmallImageFile=small-55.png,small-83.png,small-110.png
WizardImageStretch=no
WizardImageBackColor=#0E0B09
WizardSmallImageBackColor=#16120F
; Coal must be closed to replace its files: close it (the app also quits itself before an update).
CloseApplications=force
RestartApplications=no
CloseApplicationsFilter=obs64.exe,node.exe,obs-browser-page.exe

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
WelcomeLabel1=Welcome to Coal
WelcomeLabel2=Coal gets you streaming in minutes: themes with your scenes, alerts, captions, AI clips and chat, all in one app.%n%nThis installs [name/ver] on your PC. Close Coal first if it's open.
FinishedHeadingLabel=Coal is ready
FinishedLabel=Coal is installed. Open it, sign in, and pick a theme to set up your stream.
ClickFinish=Click Finish to close Setup.
WizardLicense=Terms of Service
LicenseLabel=Please read Coal's Terms of Service.
LicenseLabel3=You need to accept these terms to install and use Coal. They're also at coalstudio.gg/terms.
LicenseAccepted=I &accept the Terms of Service
LicenseNotAccepted=I &do not accept

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"

[InstallDelete]
; An update replaces the app and engine completely (settings live in %APPDATA%\coal and are kept).
Type: filesandordirs; Name: "{app}\Coal"
; 0.5.0/0.5.1 put the engine beside the app, where Coal doesn't look for it
Type: filesandordirs; Name: "{app}\engine"

[Files]
Source: "{#Stage}\Coal\*"; DestDir: "{app}\Coal"; Flags: ignoreversion recursesubdirs createallsubdirs
; Coal looks for its engine (Coal Hub, AI clips) at Coal\engine, next to bin and data.
Source: "{#Stage}\engine\*"; DestDir: "{app}\Coal\engine"; Flags: ignoreversion recursesubdirs createallsubdirs
; Coal Core is GPL: its license and where to get the source go next to the app.
Source: "..\COPYING"; DestDir: "{app}"; DestName: "LICENSE (Coal Core, GPL).txt"; Flags: ignoreversion
Source: "THIRD-PARTY-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Coal"; Filename: "{app}\Coal\bin\64bit\obs64.exe"; WorkingDir: "{app}\Coal\bin\64bit"
Name: "{autodesktop}\Coal"; Filename: "{app}\Coal\bin\64bit\obs64.exe"; WorkingDir: "{app}\Coal\bin\64bit"; Tasks: desktopicon

[Run]
; After a normal install: offer to open Coal. After an update (/LAUNCH): open it again by itself.
Filename: "{app}\Coal\bin\64bit\obs64.exe"; WorkingDir: "{app}\Coal\bin\64bit"; Description: "Open Coal"; Flags: nowait postinstall skipifsilent
Filename: "{app}\Coal\bin\64bit\obs64.exe"; WorkingDir: "{app}\Coal\bin\64bit"; Flags: nowait; Check: LaunchRequested

[Code]
function LaunchRequested: Boolean; forward;

const
  CoalUninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{6E1B0C4A-3F7D-4C55-9C2E-C0A15D7E0A11}_is1';

var
  MaintenancePage: TInputOptionWizardPage;
  InstalledVersion, UninstallExe: String;
  LeavingQuietly: Boolean;

// Already installed? (Coal installs per user, so it's under HKCU.)
function CoalInstalled: Boolean;
var
  s: String;
begin
  Result := False;
  if RegQueryStringValue(HKCU, CoalUninstallKey, 'UninstallString', s) then
  begin
    UninstallExe := RemoveQuotes(s);
    if not RegQueryStringValue(HKCU, CoalUninstallKey, 'DisplayVersion', InstalledVersion) then
      InstalledVersion := '';
    Result := FileExists(UninstallExe);
  end;
end;

// When Coal is already on this PC, the first page asks: repair/update it, or uninstall it.
procedure InitializeWizard;
var
  first: String;
begin
  if WizardSilent or not CoalInstalled then
    exit;
  if InstalledVersion = '{#CoalVersion}' then
    first := 'Repair Coal ' + InstalledVersion + ' (puts back any missing or broken files)'
  else if InstalledVersion <> '' then
    first := 'Update Coal ' + InstalledVersion + ' to {#CoalVersion}'
  else
    first := 'Repair or update Coal';
  MaintenancePage := CreateInputOptionPage(wpWelcome, 'Coal is already installed',
    'What would you like to do?',
    'Your scenes, settings and sign-in are kept either way unless you uninstall.', True, False);
  MaintenancePage.Add(first);
  MaintenancePage.Add('Uninstall Coal');
  MaintenancePage.SelectedValueIndex := 0;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  code: Integer;
begin
  Result := True;
  if (MaintenancePage <> nil) and (CurPageID = MaintenancePage.ID) and (MaintenancePage.SelectedValueIndex = 1) then
  begin
    // Hand over to Coal's own uninstaller (it asks to confirm), then close this window.
    if not Exec(UninstallExe, '', ExtractFileDir(UninstallExe), SW_SHOW, ewNoWait, code) then
      MsgBox('Couldn''t start the uninstaller. You can also remove Coal from Windows Settings > Apps.', mbError, MB_OK);
    LeavingQuietly := True;
    WizardForm.Close;
    Result := False;
  end;
end;

procedure CancelButtonClick(CurPageID: Integer; var Cancel, Confirm: Boolean);
begin
  if LeavingQuietly then
    Confirm := False;
end;

// Update mode: Coal started this installer and is closing itself. Wait for it to be fully gone before
// touching its files (up to a minute), so it never sees its files disappear while it shuts down.
function InitializeSetup(): Boolean;
var
  i: Integer;
begin
  if LaunchRequested then
  begin
    i := 0;
    while CheckForMutexes('OBSStudioCore') and (i < 120) do
    begin
      Sleep(500);
      i := i + 1;
    end;
  end;
  Result := True;
end;

function LaunchRequested: Boolean;
var
  i: Integer;
begin
  Result := False;
  for i := 1 to ParamCount do
    if CompareText(ParamStr(i), '/LAUNCH') = 0 then
      Result := True;
end;
