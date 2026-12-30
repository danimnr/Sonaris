; Single download. Sonaris needs nothing else; the unmodified VB-CABLE package travels along as an option.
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
; Only the voice modulator needs it, so it is opt-in. Monitoring works without it.
Name: "cable"; Description: "Instalar VB-CABLE (solo para enviar la voz modificada a Discord y juegos)"; Flags: unchecked; Check: CableMissing

[Files]
Source: "..\build\Release\Sonaris.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "vbcable-notice.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\third_party\vbcable\package\*"; DestDir: "{app}\vbcable"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{group}\Sonaris"; Filename: "{app}\Sonaris.exe"
Name: "{autodesktop}\Sonaris"; Filename: "{app}\Sonaris.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Sonaris.exe"; Description: "{cm:LaunchProgram,Sonaris}"; Flags: postinstall nowait runasoriginaluser skipifsilent; Check: CanLaunch

[UninstallRun]
Filename: "{app}\Sonaris.exe"; Parameters: "--quit"; RunOnceId: "QuitSonaris"

[Code]
var
  CableInstalledNow: Boolean;

{ Service name taken from VB-CABLE's INF. }
function CableMissing(): Boolean;
begin
  Result := not RegKeyExists(HKLM64, 'SYSTEM\CurrentControlSet\Services\VBAudioVACMME');
end;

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
  if (CurStep <> ssPostInstall) or not WizardIsTaskSelected('cable') then exit;
  WizardForm.StatusLabel.Caption := 'Instalando VB-CABLE (Windows pedirá confirmar el controlador)...';
  if Exec(ExpandConstant('{app}\vbcable\VBCABLE_Setup_x64.exe'), '-i -h', ExpandConstant('{app}\vbcable'), SW_SHOW, ewWaitUntilTerminated, Code) and (Code = 0) then
    CableInstalledNow := True
  else
    MsgBox('No se pudo instalar VB-CABLE. Sonaris funciona igual para monitorizar; puedes instalarlo luego desde la pestaña Modulador.', mbInformation, MB_OK);
end;

function NeedRestart(): Boolean;
begin
  Result := CableInstalledNow;
end;
