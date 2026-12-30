[Setup]
AppId=Kivovik
AppName=Kivovik
AppVersion={#DisplayVersion}
AppPublisher=QyQj
AppPublisherURL=https://github.com/QyQj/Kivovik
AppUpdatesURL=https://github.com/QyQj/Kivovik/releases
DefaultDirName={code:DefaultDirectory}
DisableDirPage=no
DirExistsWarning=no
AllowRootDirectory=no
AllowNetworkDrive=no
AllowUNCPath=no
UsePreviousAppDir=no
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\Kivovik.exe
SetupIconFile=..\..\assets\Kivovik.ico
VersionInfoProductName=Kivovik
VersionInfoProductVersion={#Version}
VersionInfoProductTextVersion={#DisplayVersion}
VersionInfoTextVersion={#DisplayVersion}
VersionInfoVersion={#Version}
OutputDir={#Output}
OutputBaseFilename=Kivovik-{#DisplayVersion}-windows-x64-setup
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
PrivilegesRequired=admin
MinVersion=10.0
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
ShowLanguageDialog=auto
CloseApplications=no
SetupMutex=Global\KivovikSetup
UninstallDisplayName=Kivovik

[Languages]
#ifdef Chinese
Name: "zh"; MessagesFile: "compiler:Default.isl,{#Chinese}"
#endif
Name: "en"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "firewall"; Description: "允许被控服务和串流通过 Windows 防火墙（所有网络，任意来源）"
Name: "virtualdisplay"; Description: "启用虚拟屏（安装或复用 MttVDD 26.12.3，旧版升级另行确认）"; Flags: unchecked
Name: "startmenuicon"; Description: "创建开始菜单快捷方式"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked
Name: "startup"; Description: "开机自启（仅在登录 Windows 后启动托盘）"; Flags: unchecked checkedonce

[Registry]
Root: HKLM64; Subkey: "Software\Kivovik"; ValueType: string; ValueName: "InstallDirectory"; ValueData: "{app}"; Flags: uninsdeletevalue uninsdeletekeyifempty

[InstallDelete]
Type: files; Name: "{commonprograms}\Kivovik\Kivovik.lnk"; Tasks: not startmenuicon
Type: files; Name: "{app}\KivovikUser.exe"
Type: files; Name: "{app}\KivovikDisplay.exe"
Type: files; Name: "{commonprograms}\Kivovik\Kivovik - 检查更新.lnk"
Type: dirifempty; Name: "{commonprograms}\Kivovik"; Tasks: not startmenuicon

[Files]
Source: "Upgrade.ps1"; Flags: dontcopy
Source: "VirtualDisplay.ps1"; Flags: dontcopy
Source: "{#Stage}-RuntimeFiles.txt"; DestName: "RuntimeFiles.txt"; Flags: dontcopy
Source: "{#Driver}\MttVDD.inf"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\MttVDD.cat"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\MttVDD.dll"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "Maintenance.ps1"; Flags: dontcopy
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs; Check: NeedsUpdate

[Icons]
Name: "{commonprograms}\Kivovik\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: startmenuicon
Name: "{commondesktop}\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Kivovik.exe"; WorkingDir: "{app}"; Description: "打开 Kivovik"; Flags: postinstall nowait skipifsilent runasoriginaluser

[UninstallDelete]
Type: dirifempty; Name: "{commonprograms}\Kivovik"
Type: dirifempty; Name: "{app}"

[Code]
var
  RestartForCleanup: Boolean;
  RestoreHostPending, LegacyListenerDisabled: Boolean;
  StartupEnabled, StartupRegistered, TasksInitialized, UpgradeMode: Boolean;
  LegacyInstall, DisplayConfigured, UpgradeDriver, KeepDriver: Boolean;
  EnableDisplay, ExternalConfig, UsePrivatePath, DisplayUnavailable: Boolean;
  PreviousDirectory, OldDriver, BackupDirectory: String;
  InstallCaption, InstallTasksLabel: String;
  UnchangedFiles: TStringList;

#include "Upgrade.iss"

function InitializeSetup: Boolean;
var
  Value: Cardinal;
  Command: String;
begin
  if not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
    'InstallLocation', PreviousDirectory) then
    RegQueryStringValue(HKLM64, 'SOFTWARE\Kivovik', 'InstallDirectory', PreviousDirectory);
  if PreviousDirectory <> '' then
    PreviousDirectory := RemoveBackslashUnlessRoot(PreviousDirectory)
  else if FileExists(ExpandConstant('{commonpf64}\Kivovik.Startup\Kivovik.exe')) then
    PreviousDirectory := ExpandConstant('{commonpf64}\Kivovik.Startup');
  StartupRegistered := RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Kivovik', Command)
    and (CompareText(Command, '"' + PreviousDirectory + '\Kivovik.exe" --after-sign-in') = 0);
  StartupEnabled := StartupRegistered;
  if not StartupEnabled then
    StartupEnabled := (RegQueryDWordValue(HKLM64, 'SOFTWARE\KivovikService', 'LogonEnabled', Value) and (Value = 1))
      or (RegQueryDWordValue(HKLM64, 'SOFTWARE\KivovikService', 'Enabled', Value) and (Value = 1));
  Result := True;
end;

function DefaultDirectory(Param: String): String;
begin
  Result := ExpandConstant('{commonpf64}\Kivovik');
  if (PreviousDirectory <> '') and (CompareText(PreviousDirectory, Result + '.Startup') <> 0) then
    Result := PreviousDirectory;
end;

function Maintenance(Script, Action: String): Boolean;
var
  Code: Integer;
  Output: TExecOutput;
  I: Integer;
  Params: String;
begin
  Params := '-NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "' + Script + '" ' + Action;
  Params := Params + ' -InstallDir "' + ExpandConstant('{app}') + '"';
  if PreviousDirectory <> '' then Params := Params + ' -Previous "' + PreviousDirectory + '"';
  if (Action = 'Prepare') or (Action = 'Migrate') then Params := Params + ' -PackageVersion "{#Version}"';
  if (Action = 'Prepare') and EnableDisplay then Params := Params + ' -CheckDisplayDriver';
  if (Action = 'Firewall') and WizardIsTaskSelected('firewall') then Params := Params + ' -AllowFirewall';
  if (Action = 'Prepare') or (Action = 'ClientAccess') then begin
    if WizardIsTaskSelected('startup') or (WizardSilent and StartupEnabled) then begin
      if not StartupRegistered or (CompareText(PreviousDirectory, ExpandConstant('{app}')) <> 0) then
        Params := Params + ' -LogonChange logon';
    end else if StartupEnabled then
      Params := Params + ' -LogonChange stop-logon';
  end;
  if KeepDriver then Params := Params + ' -KeepDriver';
  if Action = 'Driver' then begin
    Params := Params + ' -Source "' + ExpandConstant('{tmp}\MttVDD') + '"';
    if UpgradeDriver then Params := Params + ' -UpgradeDriver';
    if UsePrivatePath then Params := Params + ' -UsePrivatePath';
  end;
  Result := ExecAndCaptureOutput(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    Params,
    ExpandConstant('{sys}'), SW_HIDE, ewWaitUntilTerminated, Code, Output);
  if Result and ((Action = 'Remove') or (Action = 'Keep')) and (Code = 3010) then
    RestartForCleanup := True
  else
    Result := Result and (Code = 0);
  for I := 0 to GetArrayLength(Output.StdOut) - 1 do begin
    Log(Output.StdOut[I]);
    if Copy(Output.StdOut[I], 1, 12) = 'OlderDriver=' then OldDriver := Copy(Output.StdOut[I], 13, MaxInt);
    if Copy(Output.StdOut[I], 1, 7) = 'Backup=' then BackupDirectory := Copy(Output.StdOut[I], 8, MaxInt);
    if Output.StdOut[I] = 'DisplayConfigured' then DisplayConfigured := True;
    if Output.StdOut[I] = 'ExternalConfig' then ExternalConfig := True;
    if Pos('DisplayUnavailable=', Output.StdOut[I]) = 1 then DisplayUnavailable := True;
    if Output.StdOut[I] = 'LegacyInstall' then LegacyInstall := True;
    if Output.StdOut[I] = 'HostRunning' then RestoreHostPending := True;
    if Output.StdOut[I] = 'LegacyListenerDisabled' then LegacyListenerDisabled := True;
    if Output.StdOut[I] = 'DisplayShared' then
      SuppressibleMsgBox('已保留其他设备正在使用或已变更的虚拟屏驱动和配置。', mbInformation, MB_OK, IDOK);
  end;
  for I := 0 to GetArrayLength(Output.StdErr) - 1 do Log(Output.StdErr[I]);
  if not Result and (GetArrayLength(Output.StdErr) > 0) then begin
    if Action = 'Resume' then
      SuppressibleMsgBox('无人值守服务恢复失败。' + #13#10 + Output.StdErr[0], mbError, MB_OK, IDOK)
    else if Action = 'Firewall' then
      SuppressibleMsgBox('主程序已安装，防火墙规则未能更新。请检查 Windows 防火墙策略。' + #13#10 + Output.StdErr[0], mbError, MB_OK, IDOK)
    else if (Action = 'Driver') or (Action = 'MigrateDisplay') then
      SuppressibleMsgBox('主程序已安装，虚拟屏设置未完成。' + #13#10 + Output.StdErr[0], mbError, MB_OK, IDOK)
    else
      SuppressibleMsgBox(Output.StdErr[0], mbError, MB_OK, IDOK);
  end else if not Result and (Action = 'Resume') then
    SuppressibleMsgBox('无法运行无人值守服务恢复脚本，请在被控机检查服务状态。', mbError, MB_OK, IDOK)
  else if not Result and (Action = 'Firewall') then
    SuppressibleMsgBox('主程序已安装，无法运行防火墙配置脚本。', mbError, MB_OK, IDOK)
  else if not Result and ((Action = 'Driver') or (Action = 'MigrateDisplay')) then
    SuppressibleMsgBox('主程序已安装，无法运行虚拟屏安装脚本。', mbError, MB_OK, IDOK);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  OldVersion, NewVersion: Int64;
begin
  if (ExtractFileName(ExpandConstant('{app}')) = '') or
     ((PreviousDirectory <> '') and (ExtractFileName(PreviousDirectory) = '')) then begin
    Result := '请选择本地固定磁盘上的独立安装目录，不能使用磁盘根目录。';
    Exit;
  end;
  OldDriver := '';
  EnableDisplay := WizardIsTaskSelected('virtualdisplay');
  DisplayConfigured := False;
  UpgradeDriver := False;
  UsePrivatePath := False;
  ExternalConfig := False;
  DisplayUnavailable := False;
  LegacyInstall := False;
  if GetPackedVersion(ExpandConstant('{app}\Kivovik.exe'), OldVersion) and
    StrToVersion('{#Version}.0', NewVersion) and (ComparePackedVersion(OldVersion, NewVersion) > 0) then
  begin
    Result := 'A newer version of Kivovik is already installed.';
    Exit;
  end;
  if EnableDisplay then ExtractTemporaryFile('VirtualDisplay.ps1');
  ExtractTemporaryFile('Upgrade.ps1');
  ExtractTemporaryFile('RuntimeFiles.txt');
  ExtractTemporaryFile('Maintenance.ps1');
  if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Prepare') then begin
    Result := '安装准备失败，请检查程序、服务及目录权限后重试。';
    Exit;
  end;
  RequestTrayExit;
  if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Stop') then begin
    Result := '无法退出 Kivovik 或停止服务，请检查运行中的程序后重试。';
    Exit;
  end;
  FindUnchangedFiles;
  if not EnableDisplay or DisplayConfigured then Exit;
  if DisplayUnavailable then begin
    EnableDisplay := False;
    SuppressibleMsgBox('无法检查已安装的 MttVDD 版本。本次仅安装主程序，保留现有驱动和配置。', mbInformation, MB_OK, IDOK);
    Exit;
  end;
  if OldDriver <> '' then begin
    if WizardSilent then
      UpgradeDriver := ExpandConstant('{param:UPGRADEVDD|0}') = '1'
    else
      UpgradeDriver := MsgBox('检测到 MttVDD ' + OldDriver + '，是否升级到 26.12.3.103？' + #13#10#13#10 +
        '先将旧驱动和配置备份至 ' + ExpandConstant('{commonappdata}\Kivovik\Backups') +
        '，再添加新版驱动。原驱动包保留。' + #13#10 +
        'MttVDD 的全机配置路径将指向 Kivovik 独立目录。选择“否”不更改驱动和配置。',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES;
    EnableDisplay := UpgradeDriver;
  end else if ExternalConfig then begin
    if WizardSilent then
      UsePrivatePath := ExpandConstant('{param:PRIVATEVDD|0}') = '1'
    else
      UsePrivatePath := MsgBox('MttVDD 已指定其他配置目录。是否切换到 Kivovik 的独立目录？' + #13#10 +
        '原文件保留，卸载时恢复原路径。此设置影响全机，请勿与依赖原配置的软件同时使用。' + #13#10 +
        '选择“否”将跳过虚拟屏设置。', mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES;
    EnableDisplay := UsePrivatePath;
  end;
end;

procedure ResumeHost;
begin
  if RestoreHostPending then begin
    RestoreHostPending := False;
    Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Resume');
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ClientReady: Boolean;
  Unattended: Cardinal;
begin
  if CurStep = ssPostInstall then begin
    if LegacyInstall and not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Migrate') then
      RaiseException('旧版安装迁移未完成，请检查服务与程序目录后重新运行安装包。');
    ClientReady := Maintenance(ExpandConstant('{app}\Maintenance.ps1'), 'ClientAccess');
    // On cancellation restore only a previously running host. After migration use the saved opt-in.
    if ClientReady then
      RestoreHostPending := RegQueryDWordValue(HKLM64, 'SOFTWARE\KivovikService', 'Unattended', Unattended)
        and (Unattended = 1);
    Maintenance(ExpandConstant('{app}\Maintenance.ps1'), 'Firewall');
    if DisplayConfigured or (not WizardIsTaskSelected('virtualdisplay') and
       RegKeyExists(HKLM64, 'SOFTWARE\Kivovik.Setup')) then
      Maintenance(ExpandConstant('{app}\Maintenance.ps1'), 'MigrateDisplay')
    else if EnableDisplay then
      Maintenance(ExpandConstant('{app}\Maintenance.ps1'), 'Driver');
    ResumeHost;
    if not ClientReady then
      RaiseException('无法更新托盘自启和配置读取权限，请重新运行安装包。');
    if (BackupDirectory <> '') and not WizardSilent then
      MsgBox('旧驱动和配置已备份到 ' + BackupDirectory + '。卸载时将保留备份。', mbInformation, MB_OK);
  end;
end;

procedure DeinitializeSetup;
begin
  ResumeHost;
  if UnchangedFiles <> nil then UnchangedFiles.Free;
end;

function UninstallNeedRestart: Boolean;
begin
  Result := RestartForCleanup;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Action: String;
  Added: Cardinal;
begin
  if CurUninstallStep = usUninstall then begin
    Action := 'Remove';
    KeepDriver := ExpandConstant('{param:KEEPVDD|0}') = '1';
    if not UninstallSilent and RegKeyExists(HKLM64, 'SOFTWARE\Kivovik.Setup') and
       (not RegQueryDWordValue(HKLM64, 'SOFTWARE\Kivovik.Setup', 'Added', Added) or (Added <> 0)) then
      KeepDriver := MsgBox('是否同时卸载由 Kivovik 添加的 MttVDD 虚拟屏驱动？' + #13#10 +
        '选“否”保留驱动。原有驱动、其他设备使用的驱动和升级备份都会保留。',
        mbConfirmation, MB_YESNO) = IDNO;
    if not UninstallSilent then
      if MsgBox('同时删除当前账户的配对身份（含便携版及旧版 EjyRDP 共用的配对）、安装目录下的设置、日志和本机缓存吗？' + #13#10 +
        '选“否”保留这些数据。开机访问授权始终移除。', mbConfirmation, MB_YESNO) = IDNO then
        Action := 'Keep';
    RequestTrayExit;
    if not Maintenance(ExpandConstant('{app}\Maintenance.ps1'), Action) then
    begin
      SuppressibleMsgBox('清理失败，卸载已中止。请退出 Kivovik 并检查权限后重试。', mbError, MB_OK, IDOK);
      Abort;
    end;
  end;
end;
