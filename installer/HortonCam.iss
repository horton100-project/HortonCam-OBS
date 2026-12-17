; Horton Cam – OBS plugin telepítő (Inno Setup 6)
; SPDX-License-Identifier: GPL-2.0-or-later
; Fordítás: release.bat (a lefordított plugint az install\horton-cam mappából veszi)

#ifndef AppVersion
  #define AppVersion "0.4.2-beta"
#endif
#ifndef FileVersion
  #define FileVersion "0.4.2.0"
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
; Az OBS hivatalos, minden felhasználónak szóló bővítménymappája, az OBS 33+ új szerkezetével:
;   plugins\horton-cam\horton-cam.dll és plugins\horton-cam\data\* (a régi bin\64bit forma „Legacy”, az OBS 34 már nem tölti be)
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
hungarian.ObsTooOld=Ehhez a pluginhoz OBS Studio 33 vagy újabb kell (a telepített: %1). Frissítsd az OBS-t: https://obsproject.com
english.ObsTooOld=This plugin needs OBS Studio 33 or newer (installed: %1). Please update OBS: https://obsproject.com

[InstallDelete]
; a 0.4.1-es és korábbi (régi, „Legacy”) elrendezés maradéka
Type: files; Name: "{app}\bin\64bit\horton-cam.dll"
Type: files; Name: "{app}\bin\64bit\horton-cam.pdb"
Type: dirifempty; Name: "{app}\bin\64bit"
Type: dirifempty; Name: "{app}\bin"

[Files]
Source: "..\install\horton-cam\bin\64bit\horton-cam.dll"; DestDir: "{app}"; Flags: ignoreversion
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

{ A telepített OBS főverziója (0 = nem található, pl. hordozható OBS: ilyenkor nem akadályozzuk). }
function ObsMajor(var VerText: String): Integer;
var
  Dir: String;
  MS, LS: Cardinal;
begin
  Result := 0;
  VerText := '';
  if not RegQueryStringValue(HKLM64, 'SOFTWARE\OBS Studio', '', Dir) then
    if not RegQueryStringValue(HKLM32, 'SOFTWARE\OBS Studio', '', Dir) then
      Exit;
  if not GetVersionNumbers(AddBackslash(Dir) + 'bin\64bit\obs64.exe', MS, LS) then
    Exit;
  Result := MS shr 16;
  VerText := Format('%d.%d.%d', [MS shr 16, MS and $FFFF, LS shr 16]);
end;

function InitializeSetup(): Boolean;
var
  Major: Integer;
  VerText: String;
begin
  Major := ObsMajor(VerText);
  if (Major > 0) and (Major < 33) then
  begin
    SuppressibleMsgBox(FmtMessage(CustomMessage('ObsTooOld'), [VerText]), mbCriticalError, MB_OK, IDOK);
    Result := False;
    Exit;
  end;
  Result := WaitForObsClosed();
end;

function InitializeUninstall(): Boolean;
begin
  Result := WaitForObsClosed();
end;
