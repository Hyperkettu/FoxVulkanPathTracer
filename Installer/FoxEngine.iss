; Fox Engine's Windows installer (Inno Setup 6). Build it with Build-Installer.ps1 beside this file, which builds the
; Release executable first and passes the paths below.
;
; Installs the editor for the current user (no administrator rights): into %LOCALAPPDATA%\Programs\Fox Engine, a folder
; the editor can write to, as it saves its scenes, settings and logs in its own folder. Registers it with Windows
; (Settings > Apps > Installed apps, and Control Panel's Programs and Features), from where it is uninstalled.
;
; The version is not set here: it is read from the executable's version resource, which comes from Core/Version.h.

#define Root ".."
#define Project Root + "\FoxVulkanPathTracer"
#ifndef BinDir
  #define BinDir Root + "\x64\Release"
#endif
#define ExeName "FoxEngine.exe"
#define Exe BinDir + "\" + ExeName

#if !FileExists(Exe)
  #error The Release executable is missing: build it first (Build-Installer.ps1 does)
#endif
#define AppName GetStringFileInfo(Exe, "ProductName")
#define AppVersion GetStringFileInfo(Exe, "ProductVersion")
#define AppPublisher GetStringFileInfo(Exe, "CompanyName")

; SDL2.dll comes with the Vulkan SDK, the C++ runtime with Visual Studio (both passed by Build-Installer.ps1)
#ifndef VulkanSdk
  #define VulkanSdk GetEnv("VULKAN_SDK")
#endif
#ifndef VcRedist
  #error Pass /DVcRedist=<Visual Studio's VC\Redist\MSVC\<version>\x64\Microsoft.VC143.CRT folder> (Build-Installer.ps1 does)
#endif

[Setup]
; The same for every version, so a newer one installs over an older one: never change it
AppId={{A02CAF0B-2DEC-4C03-99DC-49FB16058809}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppComments=Vulkan path tracing game engine and editor
VersionInfoVersion={#AppVersion}
VersionInfoProductName={#AppName}
VersionInfoDescription={#AppName} Setup
; Per user: {autopf} is %LOCALAPPDATA%\Programs
PrivilegesRequired=lowest
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
SetupIconFile={#Project}\FoxEngine.ico
UninstallDisplayIcon={app}\{#ExeName}
UninstallDisplayName={#AppName}
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
OutputDir=Output
OutputBaseFilename=FoxEngineSetup-{#AppVersion}
; A running editor is closed before its files are replaced or removed
CloseApplications=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
; The engine
Source: "{#Exe}"; DestDir: "{app}"; Flags: ignoreversion
; The TRELLIS.2 plugin's generator (its models are downloaded by the plugin)
Source: "{#BinDir}\FoxTrellis.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
; The Qwen3-TTS plugin's, likewise
Source: "{#BinDir}\FoxSpeech.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#BinDir}\*.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#VulkanSdk}\Bin\SDL2.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#VcRedist}\msvcp140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#VcRedist}\vcruntime140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#VcRedist}\vcruntime140_1.dll"; DestDir: "{app}"; Flags: ignoreversion
; The C# scripting host
Source: "{#BinDir}\Scripting\*"; DestDir: "{app}\Scripting"; Excludes: "*.pdb,*.xml"; Flags: ignoreversion recursesubdirs
; Compiled shaders, and the assets
Source: "{#Project}\Shaders\*.spv"; DestDir: "{app}\Shaders"; Flags: ignoreversion
Source: "{#Project}\Animations\*"; DestDir: "{app}\Animations"; Flags: ignoreversion recursesubdirs
Source: "{#Project}\Fonts\*"; DestDir: "{app}\Fonts"; Flags: ignoreversion recursesubdirs
Source: "{#Project}\Models\*"; DestDir: "{app}\Models"; Excludes: "*.blend,*.blend1"; Flags: ignoreversion recursesubdirs
Source: "{#Project}\Sounds\*"; DestDir: "{app}\Sounds"; Flags: ignoreversion recursesubdirs
Source: "{#Project}\Textures\*"; DestDir: "{app}\Textures"; Flags: ignoreversion recursesubdirs
; What the user edits: an update installs what is new, and keeps the user's own versions of the rest
Source: "{#Project}\Scenes\*"; DestDir: "{app}\Scenes"; Flags: onlyifdoesntexist recursesubdirs
Source: "{#Project}\Prefabs\*"; DestDir: "{app}\Prefabs"; Flags: onlyifdoesntexist recursesubdirs skipifsourcedoesntexist
Source: "{#Project}\Materials\*"; DestDir: "{app}\Materials"; Flags: onlyifdoesntexist recursesubdirs skipifsourcedoesntexist
Source: "{#Project}\Effects\*"; DestDir: "{app}\Effects"; Flags: onlyifdoesntexist recursesubdirs skipifsourcedoesntexist
Source: "{#Project}\Scripts\*"; DestDir: "{app}\Scripts"; Excludes: "\bin\*,\obj\*,*.csproj.user"; Flags: onlyifdoesntexist recursesubdirs
Source: "{#Project}\Settings\Input.json"; DestDir: "{app}\Settings"; Flags: onlyifdoesntexist
Source: "{#Project}\Settings\Render.json"; DestDir: "{app}\Settings"; Flags: onlyifdoesntexist

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#ExeName}"; WorkingDir: "{app}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#ExeName}"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#ExeName}"; WorkingDir: "{app}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; What the editor made itself (the user's own scenes, scripts and models are kept)
Type: files; Name: "{app}\Editor.log"
Type: files; Name: "{app}\Settings\Mcp.json"
Type: filesandordirs; Name: "{app}\Scripts\bin"
Type: filesandordirs; Name: "{app}\Scripts\obj"

[Code]
// Scripts run on .NET 10: without its runtime the editor still works, but no script does
function DotNetRuntimeInstalled(): Boolean;
var
  Found: TFindRec;
begin
  Result := FindFirst(ExpandConstant('{commonpf64}\dotnet\shared\Microsoft.NETCore.App\10.*'), Found);
  if Result then
    FindClose(Found);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ErrorCode: Integer;
begin
  if (CurStep = ssPostInstall) and not DotNetRuntimeInstalled() and not WizardSilent() then
  begin
    if MsgBox('Fox Engine''s scripts need the .NET 10 runtime, which is not installed. The editor runs without it, '
      + 'but no script does.' + #13#10#13#10 + 'Open the .NET 10 download page?', mbConfirmation, MB_YESNO) = IDYES then
      ShellExec('open', 'https://dotnet.microsoft.com/download/dotnet/10.0', '', '', SW_SHOWNORMAL, ewNoWait, ErrorCode);
  end;
end;
