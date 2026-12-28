; Sonilink Windows VST3 Installer (Inno Setup 6)
#define MyAppName "Sonilink"
#define MyAppVersion "1.2.0"
#define MyAppPublisher "Troy Torres"
#define MyAppURL "https://github.com/Troy-music/sonilink"
#define BuildVst3Path "..\build\VST3\Release\Sonilink.vst3"

[Setup]
AppId={{7A9E4C21-5D3B-4F8A-B102-8E6C3A9D5F01}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
DefaultDirName={commoncf64}\VST3\Sonilink.vst3
DisableDirPage=yes
DefaultGroupName={#MyAppName}
OutputDir=..\dist
OutputBaseFilename=Sonilink-VST3-Setup-{#MyAppVersion}-x64
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
WizardStyle=modern

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "{#BuildVst3Path}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\README.txt"; DestDir: "{commonpf}\Sonilink"; Flags: ignoreversion isreadme
Source: "..\LICENSE"; DestDir: "{commonpf}\Sonilink"; Flags: ignoreversion

[Icons]
Name: "{group}\Sonilink User Guide"; Filename: "{commonpf}\Sonilink\README.txt"
Name: "{group}\Uninstall Sonilink"; Filename: "{uninstallexe}"

[Messages]
WelcomeLabel2=This will install Sonilink {#MyAppVersion} (Accessible Real-Time Audio Streaming VST3 Plugin for REAPER) by Troy Torres into your 64-bit VST3 plugins folder.%n%n"Your Studio. Your Sound. Anywhere."

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
begin
  if CurStep = ssPostInstall then
  begin
    // Note: Windows Firewall rule allows local Wi-Fi streaming on private networks only
    Exec('netsh.exe', 'advfirewall firewall add rule name="Sonilink Audio Streaming (LAN)" dir=in action=allow protocol=TCP localport=45451 profile=private', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Exec('netsh.exe', 'advfirewall firewall add rule name="Sonilink Audio Discovery (LAN)" dir=in action=allow protocol=UDP localport=45450 profile=private', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Exec('netsh.exe', 'advfirewall firewall add rule name="Sonilink Audio Data (LAN)" dir=in action=allow protocol=UDP localport=45452 profile=private', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ResultCode: Integer;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    Exec('netsh.exe', 'advfirewall firewall delete rule name="Sonilink Audio Streaming (LAN)"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Exec('netsh.exe', 'advfirewall firewall delete rule name="Sonilink Audio Discovery (LAN)"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Exec('netsh.exe', 'advfirewall firewall delete rule name="Sonilink Audio Data (LAN)"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  end;
end;
