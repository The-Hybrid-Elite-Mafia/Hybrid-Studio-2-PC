; Hybrid Studio 2.0 - Inno Setup 6 script
;
; Build:  iscc /DBuildDir="<path to HybridStudio_artefacts\Release>" /DAppVersion=2.2.0 Installer\HEMStudioSuite.iss
;
; Faceplates and the manual are taken from the source Assets folder (not the build folder), so
; editing them always reaches the installer even when the exe did not need relinking.
;
; Upgrade safety:
;   - AppId is fixed forever -> new versions install over the old one in place.
;   - User settings live in %APPDATA%\Hybrid Elite Mafia\HybridStudio2.settings (written by the app,
;     never listed here, so neither upgrades nor uninstall touch them).
;   - Projects/exports live in Documents\Hybrid Elite Mafia\{Projects,Exports}; the folders are created
;     with uninsneveruninstall so user work survives uninstall and upgrades.
;   - The exe is linked against the static MSVC runtime (CMAKE_MSVC_RUNTIME_LIBRARY), so no VC++
;     redistributable is required.

#ifndef AppVersion
  #define AppVersion "2.2.0"
#endif
#ifndef BuildDir
  #define BuildDir "..\build\HybridStudio_artefacts\Release"
#endif

#define AppName      "Hybrid Studio 2.0"
#define AppPublisher "Hybrid Elite Mafia"
#define AppExe       "Hybrid Studio 2.0.exe"
#define ProgId       "HybridEliteMafia.HemProject"

[Setup]
AppId={{356D2FD7-D7AA-4AE0-9757-94932AB026DD}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={autopf}\{#AppPublisher}\{#AppName}
DefaultGroupName={#AppPublisher}
UsePreviousAppDir=yes
UsePreviousGroup=yes
DisableProgramGroupPage=yes
OutputDir=Output
OutputBaseFilename=HybridStudio2-Setup-{#AppVersion}
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
ChangesAssociations=yes
; Never close a running copy for the user: versions before 2.2.0 quit without asking about unsaved work.
; Setup and Uninstall see the running app (JUCE single-instance lock) and ask the user to close it first.
AppMutex=Global\juceAppLock_{#AppName},juceAppLock_{#AppName}
CloseApplications=yes
RestartApplications=no
SetupIconFile=HEM-Studio.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
VersionInfoVersion={#AppVersion}
VersionInfoCopyright=Copyright (c) 2026 Steven Reliford / Hybrid Elite Mafia
AppCopyright=Copyright (c) 2026 Steven Reliford / Hybrid Elite Mafia. Free software - all rights reserved.
; "I accept the agreement" page: users must accept the free license before installing
LicenseFile=EULA.txt

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "fileassoc"; Description: "Open .hemproj project files with {#AppName}"; GroupDescription: "File associations:"

[Dirs]
Name: "{userdocs}\Hybrid Elite Mafia\Projects"; Flags: uninsneveruninstall
Name: "{userdocs}\Hybrid Elite Mafia\Exports";  Flags: uninsneveruninstall

[Files]
Source: "{#BuildDir}\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\Assets\Faceplates\*.png"; DestDir: "{app}\Assets\Faceplates"; Flags: ignoreversion
Source: "EULA.txt"; DestDir: "{app}"; DestName: "License.txt"; Flags: ignoreversion
Source: "..\Assets\Manual\*"; DestDir: "{app}\Manual"; Flags: ignoreversion recursesubdirs

[InstallDelete]
; clear stale faceplates from older versions before copying the current set
Type: files; Name: "{app}\Assets\Faceplates\*.png"

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"
Name: "{group}\{#AppName} User Manual"; Filename: "{app}\Manual\index.html"
Name: "{group}\{#AppName} License"; Filename: "{app}\License.txt"
Name: "{group}\Projects Folder"; Filename: "{userdocs}\Hybrid Elite Mafia\Projects"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\.hemproj"; ValueType: string; ValueName: ""; ValueData: "{#ProgId}"; Flags: uninsdeletevalue; Tasks: fileassoc
Root: HKA; Subkey: "Software\Classes\{#ProgId}"; ValueType: string; ValueName: ""; ValueData: "Hybrid Studio Project"; Flags: uninsdeletekey; Tasks: fileassoc
Root: HKA; Subkey: "Software\Classes\{#ProgId}\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#AppExe},0"; Tasks: fileassoc
Root: HKA; Subkey: "Software\Classes\{#ProgId}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExe}"" ""%1"""; Tasks: fileassoc

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent
