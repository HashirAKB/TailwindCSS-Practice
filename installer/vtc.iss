; Inno Setup 6 script for Virtual Training Camera.
; Build:  iscc /DBinDir=<x64 bin dir> /DBinDir32=<win32 bin dir> /DFfmpegBin=<ffmpeg bin dir> /DMyAppVersion=1.0.0 vtc.iss

#ifndef MyAppVersion
  #define MyAppVersion "1.0.0"
#endif
#define MyAppName "Virtual Training Camera"

[Setup]
AppId={{B7C3B0F4-5C5E-4F44-9E34-6F3E5B7A9D21}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=Virtual Training Camera
DefaultDirName={autopf}\VirtualTrainingCamera
DefaultGroupName={#MyAppName}
OutputDir=..\dist
OutputBaseFilename=VirtualTrainingCamera-Setup-{#MyAppVersion}
Compression=lzma2
SolidCompression=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
AppMutex=VirtualTrainingCameraController
CloseApplications=yes
RestartApplications=no
SetupLogging=yes
DisableProgramGroupPage=yes
WizardStyle=modern
UninstallDisplayName={#MyAppName}

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; Flags: unchecked
Name: "dsfilter"; Description: "Also add a DirectShow camera for older desktop apps (recommended)"; Check: IsWin11

[Dirs]
Name: "{commonappdata}\VirtualTrainingCamera"; Permissions: users-modify
Name: "{commonappdata}\VirtualTrainingCamera\logs"; Permissions: users-modify

[Files]
Source: "{#BinDir}\vtc_controller.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\vtc_register.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\vtc_mf.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#BinDir}\vtc_ds.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#BinDir32}\vtc_ds32.dll"; DestDir: "{app}\x86"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#FfmpegBin}\*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Virtual Training Camera Controller"; Filename: "{app}\vtc_controller.exe"
Name: "{group}\Uninstall Virtual Training Camera"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Virtual Training Camera Controller"; Filename: "{app}\vtc_controller.exe"; Tasks: desktopicon

[Run]
; Let the Windows camera service (LOCAL SERVICE) and UWP apps read the shared frame buffer.
Filename: "{sys}\icacls.exe"; Parameters: """{commonappdata}\VirtualTrainingCamera"" /grant *S-1-5-19:(OI)(CI)RX /grant *S-1-15-2-1:(OI)(CI)RX /C"; Flags: runhidden; StatusMsg: "Setting permissions..."
; Windows 11: native Media Foundation virtual camera
Filename: "{sys}\regsvr32.exe"; Parameters: "/s ""{app}\vtc_mf.dll"""; Flags: runhidden; Check: IsWin11; StatusMsg: "Registering camera (Windows 11)..."
Filename: "{app}\vtc_register.exe"; Parameters: "install"; Flags: runhidden; Check: IsWin11; StatusMsg: "Creating virtual camera..."
; DirectShow camera: always on Windows 10; optional on Windows 11 (named "... (DirectShow)")
Filename: "{sys}\regsvr32.exe"; Parameters: "/s ""{app}\vtc_ds.dll"""; Flags: runhidden; Check: not IsWin11; StatusMsg: "Registering DirectShow camera (64-bit)..."
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/s ""{app}\x86\vtc_ds32.dll"""; Flags: runhidden; Check: not IsWin11; StatusMsg: "Registering DirectShow camera (32-bit)..."
Filename: "{sys}\regsvr32.exe"; Parameters: "/s /i:suffix ""{app}\vtc_ds.dll"""; Flags: runhidden; Check: IsWin11; Tasks: dsfilter; StatusMsg: "Registering DirectShow camera (64-bit)..."
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/s /i:suffix ""{app}\x86\vtc_ds32.dll"""; Flags: runhidden; Check: IsWin11; Tasks: dsfilter; StatusMsg: "Registering DirectShow camera (32-bit)..."
Filename: "{app}\vtc_controller.exe"; Description: "Start the controller"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM vtc_controller.exe"; Flags: runhidden; RunOnceId: "KillController"
Filename: "{app}\vtc_register.exe"; Parameters: "uninstall"; Flags: runhidden; RunOnceId: "RemoveMfCamera"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\vtc_mf.dll"""; Flags: runhidden; RunOnceId: "UnregMf"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\vtc_ds.dll"""; Flags: runhidden; RunOnceId: "UnregDs64"
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/u /s ""{app}\x86\vtc_ds32.dll"""; Flags: runhidden; RunOnceId: "UnregDs32"

[UninstallDelete]
Type: filesandordirs; Name: "{commonappdata}\VirtualTrainingCamera"

[Code]
function IsWin11: Boolean;
var
  V: TWindowsVersion;
begin
  GetWindowsVersionEx(V);
  Result := (V.Major = 10) and (V.Build >= 22000);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
  Msg: String;
begin
  if CurStep = ssPostInstall then
  begin
    if (not Exec(ExpandConstant('{app}\vtc_register.exe'), 'check', '', SW_HIDE, ewWaitUntilTerminated, ResultCode)) or (ResultCode <> 0) then
      Msg := 'The camera was installed but is not visible yet. Try restarting the PC. If it is still missing, see the logs in ' +
             ExpandConstant('{commonappdata}\VirtualTrainingCamera\logs') + '.' + #13#10#13#10;
    Msg := Msg + 'For the microphone feed, also install the free "VB-Audio Virtual Cable" (https://vb-audio.com/Cable/), then choose "CABLE Output" as the microphone in your target application.';
    if not WizardSilent then
      MsgBox(Msg, mbInformation, MB_OK);
  end;
end;
