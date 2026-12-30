; Single download: installs Sonaris and, only if missing, the unmodified VB-CABLE package.
#define Version "0.1.0"

[Setup]
AppId={{6A1F7C52-3B8E-4E0B-9C55-50A4A2E3D1F7}
AppName=Sonaris
AppVersion={#Version}
AppPublisher=danimnr
AppPublisherURL=https://github.com/danimnr/Sonaris
DefaultDirName={autopf}\Sonaris
DefaultGroupName=Sonaris
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
OutputDir=..\dist
OutputBaseFilename=SonarisSetup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
SetupIconFile=..\assets\sonaris.ico
WizardSmallImageFile=..\assets\wizard-small.bmp
UninstallDisplayIcon={app}\Sonaris.exe
InfoBeforeFile=vbcable-notice.txt

[Languages]
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked
Name: "startup"; Description: "Iniciar Sonaris con Windows (en la bandeja)"; Flags: unchecked

[Files]
Source: "..\build\Release\Sonaris.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "vbcable-notice.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\third_party\vbcable\package\*"; DestDir: "{app}\vbcable"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{group}\Sonaris"; Filename: "{app}\Sonaris.exe"
Name: "{autodesktop}\Sonaris"; Filename: "{app}\Sonaris.exe"; Tasks: desktopicon
Name: "{commonstartup}\Sonaris"; Filename: "{app}\Sonaris.exe"; Parameters: "--tray"; Tasks: startup

[Run]
Filename: "{app}\Sonaris.exe"; Description: "{cm:LaunchProgram,Sonaris}"; Flags: postinstall nowait runasoriginaluser skipifsilent; Check: CanLaunch

[UninstallRun]
Filename: "{app}\Sonaris.exe"; Parameters: "--quit"; RunOnceId: "QuitSonaris"

[Code]
var
  CableInstalledNow: Boolean;

{ A freshly installed cable needs a restart, so do not launch yet. }
function CanLaunch(): Boolean;
begin
  Result := not CableInstalledNow;
end;

function InitializeSetup(): Boolean;
begin
  CableInstalledNow := False;
  Result := True;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code: Integer;
begin
  { Close a running copy so its executable can be replaced. }
  if FileExists(ExpandConstant('{autopf}\Sonaris\Sonaris.exe')) then
  begin
    Exec(ExpandConstant('{autopf}\Sonaris\Sonaris.exe'), '--quit', '', SW_HIDE, ewWaitUntilTerminated, Code);
    Sleep(1000);
  end;
  Result := '';
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
begin
  if CurStep <> ssPostInstall then exit;
  if Exec(ExpandConstant('{app}\Sonaris.exe'), '--check-cable', '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0) then exit;
  WizardForm.StatusLabel.Caption := 'Instalando VB-CABLE (Windows pedirá confirmar el controlador)...';
  if Exec(ExpandConstant('{app}\vbcable\VBCABLE_Setup_x64.exe'), '-i -h', ExpandConstant('{app}\vbcable'), SW_SHOW, ewWaitUntilTerminated, Code) and (Code = 0) then
    CableInstalledNow := True
  else
    MsgBox('No se pudo instalar VB-CABLE. Puedes hacerlo desde ' + ExpandConstant('{app}\vbcable') + ' o desde www.vb-cable.com.', mbError, MB_OK);
end;

function NeedRestart(): Boolean;
begin
  Result := CableInstalledNow;
end;
