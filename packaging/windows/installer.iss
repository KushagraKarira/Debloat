#ifndef MyAppVersion
  #define MyAppVersion "2.0.0"
#endif
#ifndef StageDir
  #define StageDir "dist-win\debloater-2.0.0-windows-x86_64"
#endif
#ifndef OutDir
  #define OutDir "."
#endif

[Setup]
AppId={{8D6E8F2C-5E4A-4B21-9B10-DEBL0AT00001}
AppName=Android Debloater
AppVersion={#MyAppVersion}
AppPublisher=Kushagra Karira
AppPublisherURL=https://github.com/KushagraKarira/Debloat
AppSupportURL=https://github.com/KushagraKarira/Debloat/issues
DefaultDirName={autopf}\Android Debloater
DefaultGroupName=Android Debloater
OutputDir={#OutDir}
OutputBaseFilename=debloater-{#MyAppVersion}-windows-x86_64-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
LicenseFile=..\..\LICENSE

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Android Debloater"; Filename: "{app}\debloater.exe"
Name: "{autodesktop}\Android Debloater"; Filename: "{app}\debloater.exe"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Additional shortcuts:"

[Run]
Filename: "{app}\debloater.exe"; Description: "Launch Android Debloater"; Flags: nowait postinstall skipifsilent
