#define MachineDir "{commoncf64}\Kivovik"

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
UninstallFilesDir={code:UninstallDirectory}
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
ShowLanguageDialog=no
CloseApplications=no
SetupMutex=Global\KivovikSetup
UninstallDisplayName=Kivovik

[Languages]
#ifdef Chinese
Name: "zh"; MessagesFile: "ChineseSimplified.isl,{#Chinese}"
#else
Name: "zh"; MessagesFile: "ChineseSimplified.isl"
#endif

[LangOptions]
DialogFontName=Microsoft YaHei UI
WelcomeFontName=Microsoft YaHei UI

[Tasks]
Name: "firewall"; Description: "允许被控服务和串流通过 Windows 防火墙（所有网络，任意来源）"
Name: "virtualdisplay"; Description: "启用虚拟屏（安装或复用 MttVDD 26.12.3，旧版升级另行确认）"; Flags: unchecked
#ifdef HidSigner
Name: "virtualhidlocal"; Description: "启用虚拟键盘和鼠标（本机自签，添加受信任的根和发布者证书）"; Flags: unchecked checkedonce
#else
Name: "virtualhid"; Description: "启用被控端虚拟键盘和鼠标（UMDF 2，按需启动本地输入服务）"; Flags: unchecked
#endif
Name: "startmenuicon"; Description: "创建开始菜单快捷方式"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked
Name: "startup"; Description: "开机自启（仅在登录 Windows 后启动托盘）"; Flags: unchecked checkedonce

[Registry]
Root: HKLM64; Subkey: "Software\Kivovik"; ValueType: string; ValueName: "InstallDirectory"; ValueData: "{app}"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKLM64; Subkey: "Software\Kivovik"; ValueType: string; ValueName: "ServiceDirectory"; ValueData: "{#MachineDir}"; Flags: uninsdeletevalue uninsdeletekeyifempty

[InstallDelete]
Type: files; Name: "{commonprograms}\Kivovik\Kivovik.lnk"; Tasks: not startmenuicon
Type: files; Name: "{app}\KivovikUser.exe"
Type: files; Name: "{app}\KivovikDisplay.exe"
Type: files; Name: "{commonprograms}\Kivovik\Kivovik - 检查更新.lnk"
Type: dirifempty; Name: "{commonprograms}\Kivovik"; Tasks: not startmenuicon

[Files]
Source: "Upgrade.ps1"; Flags: dontcopy
Source: "VirtualDisplay.ps1"; Flags: dontcopy
#ifdef HidSigner
Source: "VirtualHidTrust.ps1"; Flags: dontcopy
#endif
Source: "{#Stage}-RuntimeFiles.txt"; DestName: "RuntimeFiles.txt"; Flags: dontcopy
Source: "{#Stage}-QtResources.txt"; DestName: "QtResources.txt"; Flags: dontcopy
Source: "{#Driver}\MttVDD.inf"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\MttVDD.cat"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\MttVDD.dll"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
#ifdef HidSigner
Source: "{#HidDriver}\KivovikHid.inf"; DestDir: "{#MachineDir}\KivovikHid"; Tasks: virtualhidlocal; Flags: deleteafterinstall ignoreversion
Source: "{#HidDriver}\KivovikHid.dll"; DestDir: "{#MachineDir}\KivovikHid"; Tasks: virtualhidlocal; Flags: deleteafterinstall ignoreversion
Source: "{#HidSigner}"; DestDir: "{#MachineDir}\KivovikHid"; Tasks: virtualhidlocal; Flags: deleteafterinstall ignoreversion
#else
Source: "{#HidDriver}\KivovikHid.inf"; DestDir: "{tmp}\KivovikHid"; Tasks: virtualhid; Flags: deleteafterinstall
Source: "{#HidDriver}\KivovikHid.cat"; DestDir: "{tmp}\KivovikHid"; Tasks: virtualhid; Flags: deleteafterinstall
Source: "{#HidDriver}\KivovikHid.dll"; DestDir: "{tmp}\KivovikHid"; Tasks: virtualhid; Flags: deleteafterinstall
#endif
Source: "Maintenance.ps1"; Flags: dontcopy
Source: "{#Stage}\*"; DestDir: "{app}"; Excludes: "*.ps1,KivovikService.exe,KivovikWorker.exe,KivovikStream.exe"; Flags: ignoreversion recursesubdirs; Check: NeedsUpdate
Source: "{#Stage}\*.exe"; DestDir: "{#MachineDir}"; Flags: ignoreversion
Source: "{#Stage}\*.dll"; DestDir: "{#MachineDir}"; Flags: ignoreversion
Source: "{#Stage}\*.ps1"; DestDir: "{#MachineDir}"; Flags: ignoreversion
Source: "{#Stage}\qt.conf"; DestDir: "{#MachineDir}"; Flags: ignoreversion
Source: "{#Stage}\networkinformation\*"; DestDir: "{#MachineDir}\networkinformation"; Flags: ignoreversion recursesubdirs
Source: "{#Stage}\platforms\*"; DestDir: "{#MachineDir}\platforms"; Flags: ignoreversion recursesubdirs
Source: "{#Stage}\tls\*"; DestDir: "{#MachineDir}\tls"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{commonprograms}\Kivovik\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: startmenuicon
Name: "{commondesktop}\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Kivovik.exe"; WorkingDir: "{app}"; Description: "打开 Kivovik"; Flags: postinstall nowait skipifsilent runasoriginaluser; Check: CanLaunchClient

[UninstallDelete]
Type: dirifempty; Name: "{#MachineDir}\KivovikHid"
Type: dirifempty; Name: "{#MachineDir}\networkinformation"
Type: dirifempty; Name: "{#MachineDir}\platforms"
Type: dirifempty; Name: "{#MachineDir}\tls"
Type: dirifempty; Name: "{#MachineDir}"
Type: dirifempty; Name: "{commonprograms}\Kivovik"
Type: dirifempty; Name: "{app}"

[Code]
var
  RestartForCleanup: Boolean;
  UpgradeTray, UpgradeService, UpgradeOwner: String;
  UpgradeProcess: THandle;
  ResumeTray, KeepHidPackage, ClientLaunchAllowed: Boolean;
  RestoreHostPending, LegacyListenerDisabled: Boolean;
  StartupEnabled, StartupRegistered, TasksInitialized, UpgradeMode: Boolean;
  LegacyInstall, LooseQtInstall, DisplayConfigured, UpgradeDriver, KeepDriver: Boolean;
  EnableDisplay, ExternalConfig, UsePrivatePath, DisplayUnavailable: Boolean;
  PreviousDirectory, PreviousUninstaller, OldDriver, BackupDirectory: String;
  InstallCaption, InstallTasksLabel: String;
  UnchangedFiles: TStringList;

#include "Upgrade.iss"
#include "QtResources.iss"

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
  if RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
    'UninstallString', Command) then PreviousUninstaller := RemoveQuotes(Command);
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

procedure ShowProgressText(const Text: String);
begin
  if IsUninstaller then begin
    UninstallProgressForm.StatusLabel.Caption := Text;
    UninstallProgressForm.Update;
  end else if WizardForm <> nil then begin
    if WizardForm.CurPageID = wpPreparing then begin
      WizardForm.PreparingLabel.Caption := Text;
      WizardForm.PreparingLabel.Visible := True;
    end else if WizardForm.CurPageID = wpInstalling then begin
      WizardForm.FilenameLabel.Caption := '';
      WizardForm.StatusLabel.Caption := Text;
    end else
      Exit;
    // Flush the new label before waiting for PowerShell or scanning installed files.
    WizardForm.Update;
  end;
end;

procedure CurInstallProgressChanged(CurProgress, MaxProgress: Integer);
var
  Text: String;
begin
  // Inno rewrites both status labels for every file. Keep the percentage in the page header.
  if (MaxProgress <= 0) or (WizardForm.FilenameLabel.Caption = '') then Exit;
  Text := '文件安装进度 ' + IntToStr(Int64(CurProgress) * 100 div MaxProgress) + '%';
  if WizardForm.PageDescriptionLabel.Caption <> Text then begin
    WizardForm.PageDescriptionLabel.Caption := Text;
    WizardForm.PageDescriptionLabel.Update;
  end;
end;

function MaintenanceProgress(const Action: String): String;
begin
  if Action = 'Prepare' then Result := '正在检查安装目录和已安装的组件…'
  else if Action = 'Stop' then Result := '正在关闭 Kivovik 并停止相关服务…'
  else if Action = 'Migrate' then Result := '正在迁移旧版设置和配对信息…'
  else if Action = 'ClientAccess' then Result := '正在更新系统服务和托盘设置…'
  else if Action = 'Firewall' then Result := '正在更新 Windows 防火墙规则…'
  else if Action = 'MigrateDisplay' then Result := '正在迁移虚拟屏设置…'
  else if Action = 'Driver' then Result := '正在配置虚拟屏驱动…'
  else if Action = 'Hid' then Result := '正在校验并配置虚拟键鼠驱动和输入服务…'
  else if Action = 'Resume' then Result := '正在恢复无人值守服务…'
  else if Action = 'Remove' then Result := '正在清理服务、驱动和本机数据…'
  else if Action = 'Keep' then Result := '正在清理服务和驱动，保留本机数据…'
  else Result := '正在配置 Kivovik…';
end;

function LocalizedMaintenanceError(const Detail: String; Code: Integer): String;
var
  I: Integer;
begin
  // Preserve actionable Chinese diagnostics. Raw PowerShell errors stay in the log.
  I := 1;
  if Pos('Windows ', Detail) = 1 then I := 9
  else if Pos('Kivovik ', Detail) = 1 then I := 9;
  if (I <= Length(Detail)) and (Ord(Detail[I]) >= $4E00) and (Ord(Detail[I]) <= $9FFF) then
    Result := Detail
  else
    Result := '维护脚本执行失败，错误代码为 ' + IntToStr(Code) + '。';
end;

function Maintenance(Script, Action: String): Boolean;
var
  Code: Integer;
  Output: TExecOutput;
  I: Integer;
  Params, Detail: String;
begin
  Params := '-NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "' + Script + '" ' + Action;
  Params := Params + ' -InstallDir "' + ExpandConstant('{app}') + '"';
  if PreviousDirectory <> '' then Params := Params + ' -Previous "' + PreviousDirectory + '"';
  if (Action = 'Prepare') or (Action = 'Migrate') then Params := Params + ' -PackageVersion "{#Version}"';
  if Action = 'Prepare' then Params := Params + ' -DisplayVersion "{#DisplayVersion}"';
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
  if KeepHidPackage then Params := Params + ' -KeepHidPackage';
#ifdef HidSigner
  if (Action = 'Hid') or ((Action = 'Prepare') and WizardIsTaskSelected('virtualhidlocal')) then
    Params := Params + ' -LocalHidSign';
#else
  if Action = 'Hid' then Params := Params + ' -Source "' + ExpandConstant('{tmp}\KivovikHid') + '"';
#endif
  if Action = 'Driver' then begin
    Params := Params + ' -Source "' + ExpandConstant('{tmp}\MttVDD') + '"';
    if UpgradeDriver then Params := Params + ' -UpgradeDriver';
    if UsePrivatePath then Params := Params + ' -UsePrivatePath';
  end;
  ShowProgressText(MaintenanceProgress(Action));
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
    if Pos('UpgradeOwner=', Output.StdOut[I]) = 1 then UpgradeOwner := Copy(Output.StdOut[I], 14, MaxInt);
    if Pos('UpgradeTray=', Output.StdOut[I]) = 1 then UpgradeTray := Copy(Output.StdOut[I], 13, MaxInt);
    if Pos('UpgradeService=', Output.StdOut[I]) = 1 then UpgradeService := Copy(Output.StdOut[I], 16, MaxInt);
    if Output.StdOut[I] = 'LegacyListenerDisabled' then LegacyListenerDisabled := True;
    if Output.StdOut[I] = 'VirtualHidRestart' then begin
      if Action = 'Hid' then
        SuppressibleMsgBox('Windows 需要重启后才能使用虚拟键鼠。可以先使用原有输入方式。', mbInformation, MB_OK, IDOK)
      else
        RestartForCleanup := True;
    end;
    if Output.StdOut[I] = 'VirtualHidShared' then
      SuppressibleMsgBox('已保留其他设备正在使用或已变更的虚拟键鼠驱动。', mbInformation, MB_OK, IDOK);
    if Output.StdOut[I] = 'DisplayShared' then
      SuppressibleMsgBox('已保留其他设备正在使用或已变更的虚拟屏驱动和配置。', mbInformation, MB_OK, IDOK);
  end;
  for I := 0 to GetArrayLength(Output.StdErr) - 1 do Log(Output.StdErr[I]);
  if not Result and (GetArrayLength(Output.StdErr) > 0) then begin
    Detail := LocalizedMaintenanceError(Output.StdErr[0], Code);
    if Action = 'Resume' then
      SuppressibleMsgBox('无人值守服务恢复失败。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else if Action = 'Firewall' then
      SuppressibleMsgBox('主程序已安装，防火墙规则未能更新。请检查 Windows 防火墙策略。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else if Action = 'Hid' then
      SuppressibleMsgBox('虚拟键鼠安装未完成。主程序仍可使用 Windows 输入。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else if (Action = 'Driver') or (Action = 'MigrateDisplay') then
      SuppressibleMsgBox('主程序已安装，虚拟屏设置未完成。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else
      SuppressibleMsgBox(Detail, mbError, MB_OK, IDOK);
  end else if not Result and (Action = 'Resume') then
    SuppressibleMsgBox('无法运行无人值守服务恢复脚本，请在被控机检查服务状态。', mbError, MB_OK, IDOK)
  else if not Result and (Action = 'Firewall') then
    SuppressibleMsgBox('主程序已安装，无法运行防火墙配置脚本。', mbError, MB_OK, IDOK)
  else if not Result and (Action = 'Hid') then
    SuppressibleMsgBox('无法运行虚拟键鼠安装脚本。主程序仍可使用 Windows 输入。', mbError, MB_OK, IDOK)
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
  UpgradeOwner := '';
  UpgradeTray := '';
  UpgradeService := '';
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
    Result := '已安装更高版本的 Kivovik，无法使用此安装包降级。';
    Exit;
  end;
  ShowProgressText('正在准备安装文件…');
  if EnableDisplay then ExtractTemporaryFile('VirtualDisplay.ps1');
#ifdef HidSigner
  if WizardIsTaskSelected('virtualhidlocal') then ExtractTemporaryFile('VirtualHidTrust.ps1');
#endif
  ExtractTemporaryFile('Upgrade.ps1');
  ExtractTemporaryFile('RuntimeFiles.txt');
  LooseQtInstall := HasLooseQtInstall;
  if LooseQtInstall then ExtractTemporaryFile('QtResources.txt');
  ExtractTemporaryFile('Maintenance.ps1');
  if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Prepare') then begin
    Result := '安装准备失败，请确认安装目录可写且程序可以正常退出后重试。';
    Exit;
  end;
  try
    if (UpgradeTray <> '') or (UpgradeService <> '') then ShowProgressText('正在通知已连接的主控端等待升级…');
    MarkUpgrade(UpgradeTray);
    MarkUpgrade(UpgradeService);
    RequestTrayExit;
    if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Stop') then begin
      Result := '无法退出 Kivovik 或停止服务，请检查运行中的程序后重试。';
      Exit;
    end;
  finally
    FinishUpgradeStop;
  end;
  if UpgradeMode then ShowProgressText('正在检查需要更新的文件…');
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
  HostWasRunning: Boolean;
  Unattended: Cardinal;
begin
  if CurStep = ssPostInstall then begin
    HostWasRunning := RestoreHostPending;
    RestoreHostPending := False;
    WizardForm.PageDescriptionLabel.Caption := '正在应用所选设置，请稍候。';
    if LegacyInstall and not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Migrate') then
      RaiseException('旧版安装迁移未完成，请检查服务与程序目录后重新运行安装包。');
    if not Maintenance(ExpandConstant('{#MachineDir}\Maintenance.ps1'), 'ClientAccess') then
      RaiseException('无法更新系统服务和托盘设置，请重新运行安装包。');
    if LooseQtInstall then begin
      ShowProgressText('正在清理旧版随附的界面资源…');
      RemoveLooseQtResources;
      if LegacyInstall then RemoveDir(PreviousDirectory);
    end;
    if LegacyInstall or LooseQtInstall then RemovePreviousUninstaller;
    // Only restore a previously running listener after the service paths were migrated.
    RestoreHostPending := HostWasRunning and RegQueryDWordValue(HKLM64, 'SOFTWARE\KivovikService', 'Unattended', Unattended)
      and (Unattended = 1);
    Maintenance(ExpandConstant('{#MachineDir}\Maintenance.ps1'), 'Firewall');
    if DisplayConfigured or (not WizardIsTaskSelected('virtualdisplay') and
       RegKeyExists(HKLM64, 'SOFTWARE\Kivovik.Setup')) then
      Maintenance(ExpandConstant('{#MachineDir}\Maintenance.ps1'), 'MigrateDisplay')
    else if EnableDisplay then
      Maintenance(ExpandConstant('{#MachineDir}\Maintenance.ps1'), 'Driver');
#ifdef HidSigner
    if WizardIsTaskSelected('virtualhidlocal') then
#else
    if WizardIsTaskSelected('virtualhid') then
#endif
      Maintenance(ExpandConstant('{#MachineDir}\Maintenance.ps1'), 'Hid');
    ResumeHost;
    if ResumeTray or not WizardSilent then ClientLaunchAllowed := OriginalUserIsStandard;
    if ResumeTray then begin
      ShowProgressText('正在恢复托盘程序…');
      RestoreTray;
    end;
    if UpgradeMode then ShowProgressText('正在完成升级…')
    else ShowProgressText('正在完成安装…');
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
    KeepHidPackage := ExpandConstant('{param:KEEPHID|0}') = '1';
    if not UninstallSilent and RegKeyExists(HKLM64, 'SOFTWARE\Kivovik.VirtualHid') then
      KeepHidPackage := MsgBox('是否同时移除由 Kivovik 添加的虚拟键鼠驱动包？' + #13#10 +
        '选“否”保留驱动包。其他设备使用的包始终保留。' + #13#10 +
        '本程序添加的本机自签证书会一并移除，保留的自签驱动包可能无法再次使用。',
        mbConfirmation, MB_YESNO) = IDNO;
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
    ShowProgressText('正在关闭 Kivovik…');
    RequestTrayExit;
    if not Maintenance(ExpandConstant('{#MachineDir}\Maintenance.ps1'), Action) then
    begin
      SuppressibleMsgBox('清理失败，卸载已中止。请退出 Kivovik 后重试。', mbError, MB_OK, IDOK);
      Abort;
    end;
    ShowProgressText('正在卸载程序文件…');
  end;
end;
