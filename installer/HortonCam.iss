; Horton Cam – OBS plugin telepítő (Inno Setup 6)
; SPDX-License-Identifier: GPL-2.0-or-later
; Fordítás: release.bat (a lefordított plugint az install\horton-cam mappából veszi)

#ifndef AppVersion
  #define AppVersion "0.2.0-beta"
#endif
#ifndef FileVersion
  #define FileVersion "0.2.0.0"
#endif

[Setup]
AppId={{98052354-B07B-4E80-A592-34BBFFC7AB43}
AppName=Horton Cam (OBS plugin)
AppVersion={#AppVersion}
AppVerName=Horton Cam {#AppVersion}
AppPublisher=horton100-project
AppPublisherURL=https://github.com/horton100-project/HortonCam-OBS
AppSupportURL=https://github.com/horton100-project/HortonCam-OBS/issues
AppUpdatesURL=https://github.com/horton100-project/HortonCam-OBS/releases
; Az OBS hivatalos, minden felhasználónak szóló bővítménymappája
DefaultDirName={commonappdata}\obs-studio\plugins\horton-cam
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
LicenseFile=..\LICENSE
SetupIconFile=horton-cam.ico
UninstallDisplayIcon={app}\horton-cam.ico
UninstallDisplayName=Horton Cam (OBS plugin)
WizardStyle=modern
WizardImageFile=wizard-large.bmp
WizardSmallImageFile=wizard-small.bmp
OutputDir=..\..\release
OutputBaseFilename=HortonCam-OBS-{#AppVersion}-setup
Compression=lzma2
SolidCompression=yes
VersionInfoVersion={#FileVersion}
VersionInfoProductName=Horton Cam

[Languages]
Name: "hungarian"; MessagesFile: "compiler:Languages\Hungarian.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
hungarian.ObsRunning=Az OBS Studio fut. Zárd be, majd kattints az Újra gombra.
english.ObsRunning=OBS Studio is running. Please close it, then click Retry.

[Files]
Source: "..\install\horton-cam\bin\64bit\horton-cam.dll"; DestDir: "{app}\bin\64bit"; Flags: ignoreversion
Source: "..\install\horton-cam\data\*"; DestDir: "{app}\data"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "horton-cam.ico"; DestDir: "{app}"; Flags: ignoreversion

[Code]
function ObsRunning(): Boolean;
var
  ResultCode: Integer;
begin
  { tasklist + find: 0 = fut az obs64.exe }
  Result := Exec(ExpandConstant('{cmd}'), '/C tasklist /FI "IMAGENAME eq obs64.exe" | find /I "obs64.exe" >NUL',
    '', SW_HIDE, ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
end;

function WaitForObsClosed(): Boolean;
begin
  Result := True;
  while ObsRunning() do
  begin
    if MsgBox(CustomMessage('ObsRunning'), mbError, MB_RETRYCANCEL) = IDCANCEL then
    begin
      Result := False;
      Exit;
    end;
  end;
end;

function InitializeSetup(): Boolean;
begin
  Result := WaitForObsClosed();
end;

function InitializeUninstall(): Boolean;
begin
  Result := WaitForObsClosed();
end;
