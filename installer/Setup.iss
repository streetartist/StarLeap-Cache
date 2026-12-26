[Setup]
AppId=StarLeap.Cache.Setup
AppName=星跃缓存
AppVersion={#ProductVersion}
AppPublisher=StarLeap
VersionInfoVersion={#ProductVersion}.0
VersionInfoProductName=StarLeap Cache
DefaultDirName={autopf}\StarLeap Cache
CreateAppDir=no
Uninstallable=no
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableWelcomePage=yes
DisableReadyPage=no
WizardStyle=modern
PrivilegesRequired=admin
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.22000
SetupIconFile={#ProductIcon}
OutputDir={#SetupOutput}
OutputBaseFilename=StarLeap-Setup-{#ProductVersion}-x64
Compression=lzma2
SolidCompression=yes
CloseApplications=no
RestartApplications=no
SetupMutex=Global\StarLeap.Cache.Setup.v1
AppMutex=Global\StarLeap.CacheConsole.v1,Global\StarLeap.Cache.Engine.v1
[Languages]
Name: "zh"; MessagesFile: "{#ChineseMessages}"
[Messages]
SetupAppTitle=星跃缓存 安装
SetupWindowTitle=星跃缓存 安装
ButtonInstall=安装
ButtonFinish=完成
[Files]
Source: "{#ProductMsi}"; DestName: "StarLeap-x64.msi"; Flags: dontcopy
[Run]
Filename: "{autopf}\StarLeap Cache\StarLeap.exe"; Description: "打开星跃缓存"; Flags: postinstall nowait skipifsilent unchecked; Check: ShowLaunch

[Code]
const
  DriverFile = 'winspd-1.0.20357.msi';
  DriverHash = 'F1157EEF805DCBEC78A477F2B4EE5ABC0049C8A9329444E5D18CAB01D3604265';
  DriverUrl = 'https://github.com/winfsp/winspd/releases/download/v1.0B1/winspd-1.0.20357.msi';
  ProductCode = '{#ProductCode}';
var
  DownloadPage: TDownloadWizardPage;
  Removing, RebootNeeded: Boolean;
function MsiQueryProductState(Product: String): Integer;
  external 'MsiQueryProductStateW@msi.dll stdcall';

function SharedDriverReady: Boolean;
var Location, ImagePath: String;
begin
  if not RegQueryStringValue(HKLM32, 'SOFTWARE\WinSpd', 'InstallDir', Location) then
    Location := ExpandConstant('{pf32}\WinSpd');
  Result := FileExists(AddBackslash(Location) + 'sys\winspd-x64.dll') and
    RegQueryStringValue(HKLM64, 'SYSTEM\CurrentControlSet\Services\WinSpd', 'ImagePath', ImagePath) and (ImagePath <> '');
end;

function RunMsi(const Args, LabelName: String): String;
var Code: Integer; Folder, FileName: String;
begin
  Result := '';
  Folder := ExpandConstant('{localappdata}\StarLeap\Logs');
  if not ForceDirectories(Folder) then begin Result := '无法创建安装日志目录。'; exit; end;
  FileName := AddBackslash(Folder) + GetDateTimeString('yyyymmdd-hhnnss', '-', '-') + '-' + LabelName + '.log';
  if not Exec(ExpandConstant('{sys}\msiexec.exe'), Args + ' /qn /norestart REBOOT=ReallySuppress /L*v "' + FileName + '"',
              '', SW_HIDE, ewWaitUntilTerminated, Code) then begin
    Result := '无法启动 Windows Installer。' + #13#10 + SysErrorMessage(Code); exit;
  end;
  Log(Format('%s: Windows Installer returned %d', [LabelName, Code]));
  if (Code = 3010) or (Code = 1641) then RebootNeeded := True
  else if Code <> 0 then Result := Format('Windows Installer 返回 %d。安装日志保存在 %s', [Code, FileName]);
end;

function EnsureDriver: String;
var LocalFile, PrivateFile: String;
begin
  Result := '';
  if SharedDriverReady then begin Log('Shared WinSpd already available; no driver action.'); exit; end;
  LocalFile := AddBackslash(ExpandConstant('{src}')) + DriverFile;
  PrivateFile := AddBackslash(ExpandConstant('{tmp}')) + DriverFile;
  if FileExists(LocalFile) then begin
    if not FileCopy(LocalFile, PrivateFile, False) then begin Result := '无法读取安装程序旁的 WinSpd 安装文件。'; exit; end;
  end else begin
    DownloadPage.Clear;
    DownloadPage.Add(DriverUrl, DriverFile, DriverHash);
    DownloadPage.Show;
    try
      try DownloadPage.Download;
      except Result := '无法获取 WinSpd 驱动。请联网重试，或将官方 ' + DriverFile +
        ' 放在安装程序旁再试。' + #13#10 + GetExceptionMessage; end;
    finally DownloadPage.Hide; end;
    if Result <> '' then exit;
  end;
  if CompareText(GetSHA256OfFile(PrivateFile), DriverHash) <> 0 then begin Result := 'WinSpd 文件校验失败，请重新获取官方安装文件。'; exit; end;
  Result := RunMsi('/i "' + PrivateFile + '"', 'WinSpd');
  if (Result = '') and not RebootNeeded and not SharedDriverReady then Result := 'WinSpd 安装完成，但 Windows 尚未提供虚拟磁盘驱动。请检查驱动状态。';
end;

procedure InitializeWizard;
var I: Integer;
begin
  for I := 1 to ParamCount do if CompareText(ParamStr(I), '/UNINSTALL') = 0 then Removing := True;
  DownloadPage := CreateDownloadPage('获取虚拟磁盘驱动', '正在从 WinSpd 官方发布页下载。', nil);
end;

function UpdateReadyMemo(Space, NewLine, UserInfo, DirInfo, TypeInfo, ComponentsInfo, GroupInfo, TasksInfo: String): String;
begin
  if Removing then Result := '卸载星跃缓存。任务配置、应用档案、缓存文件及共享 WinSpd 驱动将保留。'
  else begin
    Result := '将安装星跃缓存管理器、缓存引擎和应用加速组件。' + NewLine + NewLine + ExpandConstant('{autopf}\StarLeap Cache') + NewLine + NewLine;
    if SharedDriverReady then Result := Result + '已检测到 WinSpd 虚拟磁盘驱动。'
    else Result := Result + '首次安装将从 WinSpd 官方发布页获取虚拟磁盘驱动。';
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var Folder, Source, PrivateFile, Args: String; Created: Boolean;
begin
  Result := '';
  if Removing then begin
    if MsiQueryProductState(ProductCode) = 5 then Result := RunMsi('/x ' + ProductCode, 'Remove');
    exit;
  end;
  Result := EnsureDriver;
  if Result <> '' then exit;
  ExtractTemporaryFile('StarLeap-x64.msi');
  PrivateFile := ExpandConstant('{tmp}\StarLeap-x64.msi');
  Folder := ExpandConstant('{autopf}\StarLeap Cache\Installer');
  Source := AddBackslash(Folder) + '{#SourceName}';
  Created := not FileExists(Source);
  if not ForceDirectories(Folder) then begin Result := '无法创建安装程序目录。'; exit; end;
  if Created then begin
    if not FileCopy(PrivateFile, Source, True) then begin Result := '无法保存 Windows Installer 程序包。'; exit; end;
  end;
  if CompareText(GetSHA256OfFile(Source), '{#MsiHash}') <> 0 then begin
    if Created then DeleteFile(Source);
    Result := '安装文件校验失败。'; exit;
  end;
  Args := '/i "' + Source + '"';
  if MsiQueryProductState(ProductCode) = 5 then Args := Args + ' REINSTALL=ALL REINSTALLMODE=vomus';
  Result := RunMsi(Args, 'StarLeap');
  if (Result <> '') and Created then begin DeleteFile(Source); RemoveDir(Folder); end;
end;
function NeedRestart: Boolean;
begin Result := RebootNeeded; end;
function ShowLaunch: Boolean;
begin Result := (not Removing) and (not RebootNeeded); end;
