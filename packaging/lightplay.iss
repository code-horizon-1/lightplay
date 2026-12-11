; LightPlay per-user installer (Inno Setup 6). No admin, no resident
; process, no service: installs to %LocalAppData%\Programs\LightPlay.
; Build: ISCC.exe /DStageDir=<portable stage folder> packaging\lightplay.iss
; File associations use the Windows Default Apps UX (capabilities +
; OpenWithProgids); UserChoice hashes are never touched.
#ifndef StageDir
  #define StageDir "..\build\stage"
#endif
#define AppName "LightPlay"
#define AppVersion "0.1.0"
#define AppExe "LightPlay.exe"

[Setup]
AppId={{7F3A9C2E-4B1D-4E8A-9C5F-2D6B8A1E0F34}
AppName={#AppName}
AppVersion={#AppVersion}
DefaultDirName={localappdata}\Programs\{#AppName}
DefaultGroupName={#AppName}
PrivilegesRequired=lowest
DisableProgramGroupPage=yes
OutputDir=..\build\installer
OutputBaseFilename=LightPlay-{#AppVersion}-setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
UninstallDisplayIcon={app}\{#AppExe}

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked
Name: "fileassoc"; Description: "Register LightPlay for media files (choose defaults in Windows Settings)"
Name: "contextmenu"; Description: "Add 'Open with LightPlay' to the file context menu"
Name: "protocol"; Description: "Handle lightplay:// links"
Name: "thumbnails"; Description: "Explorer video thumbnails (LightPlay provider)"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Registry]
; Application capabilities (Default Apps page lists LightPlay).
Root: HKCU; Subkey: "Software\LightPlay\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "LightPlay"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\LightPlay\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "Fast, lightweight Windows 10 video player with precise audio control"
Root: HKCU; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "LightPlay"; ValueData: "Software\LightPlay\Capabilities"; Flags: uninsdeletevalue
; ProgID + open command.
Root: HKCU; Subkey: "Software\Classes\LightPlay.Media"; ValueType: string; ValueData: "LightPlay media file"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\LightPlay.Media\DefaultIcon"; ValueType: string; ValueData: "{app}\{#AppExe},0"
Root: HKCU; Subkey: "Software\Classes\LightPlay.Media\shell\open\command"; ValueType: string; ValueData: """{app}\{#AppExe}"" ""%1"""
; Context menu on all files (optional task).
Root: HKCU; Subkey: "Software\Classes\*\shell\LightPlay"; ValueType: string; ValueData: "Open with LightPlay"; Tasks: contextmenu; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\*\shell\LightPlay\command"; ValueType: string; ValueData: """{app}\{#AppExe}"" ""%1"""; Tasks: contextmenu
; lightplay:// protocol (optional task).
Root: HKCU; Subkey: "Software\Classes\lightplay"; ValueType: string; ValueData: "URL:LightPlay Protocol"; Tasks: protocol; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\lightplay"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""; Tasks: protocol
Root: HKCU; Subkey: "Software\Classes\lightplay\shell\open\command"; ValueType: string; ValueData: """{app}\{#AppExe}"" ""%1"""; Tasks: protocol

[Code]
const
  Extensions: array[0..29] of String = (
    '.mp4', '.mkv', '.avi', '.mov', '.wmv', '.flv', '.webm', '.m4v',
    '.mpg', '.mpeg', '.ts', '.m2ts', '.vob', '.3gp', '.ogv', '.rmvb',
    '.mp3', '.flac', '.wav', '.ogg', '.opus', '.m4a', '.aac', '.wma',
    '.ape', '.alac', '.aiff', '.mid', '.mka', '.ac3');

procedure RegisterThumbnails;
var
  I: Integer;
  VideoExts: array[0..15] of String;
begin
  VideoExts[0] := '.mp4'; VideoExts[1] := '.mkv'; VideoExts[2] := '.avi';
  VideoExts[3] := '.mov'; VideoExts[4] := '.wmv'; VideoExts[5] := '.flv';
  VideoExts[6] := '.webm'; VideoExts[7] := '.m4v'; VideoExts[8] := '.mpg';
  VideoExts[9] := '.mpeg'; VideoExts[10] := '.ts'; VideoExts[11] := '.m2ts';
  VideoExts[12] := '.vob'; VideoExts[13] := '.3gp'; VideoExts[14] := '.ogv';
  VideoExts[15] := '.rmvb';
  for I := 0 to 15 do
    RegWriteStringValue(HKCU,
      'Software\Classes\' + VideoExts[I] +
      '\shellex\{E357FCCD-A995-4576-B01F-234630154E96}',
      '', '{436F3ACB-76A8-4C56-B937-60B274B4D8AA}');
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  I: Integer;
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('fileassoc') then
  begin
    for I := 0 to High(Extensions) do
    begin
      RegWriteStringValue(HKCU,
        'Software\LightPlay\Capabilities\FileAssociations',
        Extensions[I], 'LightPlay.Media');
      RegWriteStringValue(HKCU,
        'Software\Classes\' + Extensions[I] + '\OpenWithProgids',
        'LightPlay.Media', '');
    end;
  end;
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('thumbnails') then
    RegisterThumbnails;
end;


procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  I: Integer;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    for I := 0 to High(Extensions) do
      RegDeleteValue(HKCU,
        'Software\Classes\' + Extensions[I] + '\OpenWithProgids',
        'LightPlay.Media');
  end;
end;

[Registry]
; Explorer thumbnail provider (optional task, per-user HKCU only).
Root: HKCU; Subkey: "Software\Classes\CLSID\{{436F3ACB-76A8-4C56-B937-60B274B4D8AA}"; ValueType: string; ValueData: "LightPlay Thumbnail Provider"; Tasks: thumbnails; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\CLSID\{{436F3ACB-76A8-4C56-B937-60B274B4D8AA}\InProcServer32"; ValueType: string; ValueData: "{app}\LightPlayThumbnail.dll"; Tasks: thumbnails
Root: HKCU; Subkey: "Software\Classes\CLSID\{{436F3ACB-76A8-4C56-B937-60B274B4D8AA}\InProcServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"; Tasks: thumbnails

[Run]
Filename: "{app}\{#AppExe}"; Description: "Launch LightPlay"; Flags: nowait postinstall skipifsilent unchecked
