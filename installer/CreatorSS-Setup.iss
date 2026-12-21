; ═══════════════════════════════════════════════════════════════════════
;  CreatorSS — clean per-user Windows installer (Inno Setup 6)
;  Built by .github/workflows/build-windows.yml on every push to main.
;
;  Per-user install ({localappdata}\CreatorSS, no admin) so the built-in
;  self-updater can replace CreatorSS.exe in place without elevation.
;  Version comes from the repo-root VERSION file (passed as
;  /DMyAppVersion=x.y.z by CI; the default below is for local builds).
; ═══════════════════════════════════════════════════════════════════════
#ifndef MyAppVersion
  #define MyAppVersion "1.1.0"
#endif
#define MyAppName "CreatorSS"
#define MyAppPublisher "CreatorSS"
#define MyAppExeName "CreatorSS.exe"
#define MyRepoURL "https://github.com/nicepro9096-prog/MurgiLauncher"

[Setup]
AppId={{6F9C2B1A-4D7E-4B58-9C3F-7A1E5D0B2C84}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppSupportURL={#MyRepoURL}
DefaultDirName={localappdata}\CreatorSS
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputBaseFilename=CreatorSS-Setup
OutputDir=Output
Compression=lzma2/max
SolidCompression=yes
SetupIconFile=..\creatorss.ico
WizardStyle=modern
UninstallDisplayName={#MyAppName}
UninstallDisplayIcon={app}\{#MyAppExeName}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
; Payload staged by CI: the standalone (preferred) or dynamic CreatorSS.exe.
Source: "dist\CreatorSS.exe"; DestDir: "{app}"; Flags: ignoreversion

[Dirs]
; Live .mp4 wallpapers live here, next to the exe (auto-scanned at startup).
Name: "{app}\backgrounds"

[Icons]
; Start Menu + Desktop shortcuts, created unconditionally.
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"

[Run]
Filename: "{app}\{#MyAppExeName}"; \
    Description: "{cm:LaunchProgram,{#MyAppName}}"; \
    Flags: nowait postinstall skipifsilent
