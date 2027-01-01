#define LegacyMachineDir "{commoncf64}\Kivovik"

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
UninstallFilesDir={app}\Uninstall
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
Name: "firewall"; Description: "允许被控服务和串流通过 Windows 防火墙"
#ifdef DisplaySigner
#define DisplayTask "virtualdisplaylocal"
#else
#define DisplayTask "virtualdisplay"
#endif
#ifdef HidSigner
#define HidTask "virtualhidlocal"
#else
#define HidTask "virtualhid"
#endif
Name: "{#DisplayTask}"; Description: "启用 Kivovik 虚拟屏"; Flags: unchecked checkedonce; Check: not ManagedDriver('Display')
Name: "{#HidTask}"; Description: "启用虚拟键盘和鼠标"; Flags: unchecked checkedonce; Check: not ManagedDriver('Hid')
Name: "startmenuicon"; Description: "创建开始菜单快捷方式"
Name: "desktopicon"; Description: "在当前用户桌面创建快捷方式"; Flags: unchecked
Name: "startup"; Description: "开机自启"; Flags: unchecked checkedonce

[Registry]
Root: HKLM64; Subkey: "Software\Kivovik"; ValueType: string; ValueName: "InstallDirectory"; ValueData: "{app}"; Flags: uninsdeletevalue uninsdeletekeyifempty

[InstallDelete]
Type: files; Name: "{commondesktop}\Kivovik.lnk"; Check: PreviousDesktopIcon(ExpandConstant('{commondesktop}\Kivovik.lnk'))
Type: files; Name: "{userdesktop}\Kivovik.lnk"; Tasks: not desktopicon; Check: PreviousDesktopIcon(ExpandConstant('{userdesktop}\Kivovik.lnk'))
Type: files; Name: "{commonprograms}\Kivovik\Kivovik.lnk"; Tasks: not startmenuicon
Type: files; Name: "{app}\KivovikUser.exe"
Type: files; Name: "{app}\KivovikDisplay.exe"
Type: files; Name: "{commonprograms}\Kivovik\Kivovik - 检查更新.lnk"
Type: dirifempty; Name: "{commonprograms}\Kivovik"; Tasks: not startmenuicon

[Files]
Source: "Upgrade.ps1"; Flags: dontcopy
Source: "Firewall.ps1"; Flags: dontcopy
Source: "VirtualDriver.ps1"; Flags: dontcopy
Source: "VirtualDriverTrust.ps1"; Flags: dontcopy
Source: "{#Stage}-RuntimeFiles.txt"; DestName: "RuntimeFiles.txt"; Flags: dontcopy
Source: "{#Stage}-QtResources.txt"; DestName: "QtResources.txt"; Flags: dontcopy
Source: "{#Stage}-LegacyMachineFiles.txt"; DestName: "LegacyMachineFiles.txt"; Flags: dontcopy
Source: "{#Stage}-LegacyCoreFiles.txt"; DestName: "LegacyCoreFiles.txt"; Flags: dontcopy
Source: "{#DisplayDriver}\KivovikDisplay.inf"; DestDir: "{tmp}\KivovikDisplay"; Check: IncludeDisplay; Flags: deleteafterinstall ignoreversion
Source: "{#DisplayDriver}\KivovikDisplay.dll"; DestDir: "{tmp}\KivovikDisplay"; Check: IncludeDisplay; Flags: deleteafterinstall ignoreversion
#ifdef DisplaySigner
Source: "{#DisplaySigner}"; DestDir: "{tmp}\KivovikDisplay"; Check: IncludeDisplay; Flags: deleteafterinstall ignoreversion
#else
Source: "{#DisplayDriver}\KivovikDisplay.cat"; DestDir: "{tmp}\KivovikDisplay"; Check: IncludeDisplay; Flags: deleteafterinstall ignoreversion
#endif
Source: "{#HidDriver}\KivovikHid.inf"; DestDir: "{tmp}\KivovikHid"; Check: IncludeHid; Flags: deleteafterinstall ignoreversion
Source: "{#HidDriver}\KivovikHid.dll"; DestDir: "{tmp}\KivovikHid"; Check: IncludeHid; Flags: deleteafterinstall ignoreversion
#ifdef HidSigner
Source: "{#HidSigner}"; DestDir: "{tmp}\KivovikHid"; Check: IncludeHid; Flags: deleteafterinstall ignoreversion
#else
Source: "{#HidDriver}\KivovikHid.cat"; DestDir: "{tmp}\KivovikHid"; Check: IncludeHid; Flags: deleteafterinstall ignoreversion
#endif
Source: "Maintenance.ps1"; Flags: dontcopy
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs; Check: NeedsUpdate

[Icons]
Name: "{commonprograms}\Kivovik\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: startmenuicon
Name: "{userdesktop}\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Kivovik.exe"; WorkingDir: "{app}"; Description: "打开 Kivovik"; Flags: postinstall nowait skipifsilent runasoriginaluser; Check: CanLaunchClient

[UninstallDelete]
Type: dirifempty; Name: "{app}\Uninstall"
Type: dirifempty; Name: "{commonprograms}\Kivovik"
#include Stage + "-ClientDirs.iss"
Type: dirifempty; Name: "{app}"

[Code]
var
  RestartForCleanup: Boolean;
  UpgradeTray, UpgradeService, UpgradeOwner: String;
  UpgradeProcess: THandle;
  ResumeTray, KeepHidPackage, ClientLaunchAllowed: Boolean;
  RestoreHostPending, LegacyListenerDisabled: Boolean;
  StartupEnabled, TasksInitialized, UpgradeMode: Boolean;
  ManagedDisplay, ManagedHid: Boolean;
  DriverUpgradeExitCode: Integer;
  LegacyInstall, LooseQtInstall, KeepDisplayPackage: Boolean;
  PreviousDirectory, PreviousUninstaller, ObsoleteDirectory: String;
  InstallCaption, InstallTasksLabel: String;
  FullMachineInstall: Boolean;
  UnchangedFiles, ObsoleteFiles: TStringList;

#include "Upgrade.iss"
#include "QtResources.iss"

function DriverRegistered(const Kind: String): Boolean;
var
  State: String;
begin
  Result := RegQueryStringValue(HKLM64, 'SOFTWARE\Kivovik.Virtual' + Kind, 'State', State) and (State <> '');
end;

function ManagedDriver(const Kind: String): Boolean;
begin
  Result := ((Kind = 'Display') and ManagedDisplay) or ((Kind = 'Hid') and ManagedHid);
end;

function IncludeDisplay: Boolean;
begin
  Result := ManagedDisplay or WizardIsTaskSelected('{#DisplayTask}');
end;

function IncludeHid: Boolean;
begin
  Result := ManagedHid or WizardIsTaskSelected('{#HidTask}');
end;

function InitializeSetup: Boolean;
var
  Command: String;
begin
  // Keep the same decision for the task page, file extraction and silent upgrades.
  ManagedDisplay := DriverRegistered('Display');
  ManagedHid := DriverRegistered('Hid');
  if not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
    'InstallLocation', PreviousDirectory) then
    RegQueryStringValue(HKLM64, 'SOFTWARE\Kivovik', 'InstallDirectory', PreviousDirectory);
  if PreviousDirectory <> '' then PreviousDirectory := RemoveBackslashUnlessRoot(PreviousDirectory);
  StartupEnabled := RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Kivovik', Command)
    and (CompareText(Command, '"' + PreviousDirectory + '\Kivovik.exe" --after-sign-in') = 0);
  Result := True;
end;

function DefaultDirectory(Param: String): String;
begin
  Result := ExpandConstant('{commonpf64}\Kivovik');
  if PreviousDirectory <> '' then Result := PreviousDirectory;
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
  else if Action = 'Migrate' then Result := '正在更新服务路径并清理原安装目录…'
  else if Action = 'ClientAccess' then Result := '正在更新系统服务和托盘设置…'
  else if Action = 'Firewall' then Result := '正在更新 Windows 防火墙规则…'
  else if Action = 'Display' then Result := '正在校验并配置虚拟屏驱动…'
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
  if (Action = 'Firewall') and WizardIsTaskSelected('firewall') then Params := Params + ' -AllowFirewall';
  if (Action = 'Prepare') or (Action = 'ClientAccess') then begin
    if WizardIsTaskSelected('startup') or (WizardSilent and StartupEnabled) then begin
      if not StartupEnabled or (CompareText(PreviousDirectory, ExpandConstant('{app}')) <> 0) then
        Params := Params + ' -LogonChange logon';
    end else if StartupEnabled then
      Params := Params + ' -LogonChange stop-logon';
  end;
  if ManagedDriver(Action) then Params := Params + ' -ManagedOnly';
  if KeepDisplayPackage then Params := Params + ' -KeepDisplayPackage';
  if KeepHidPackage then Params := Params + ' -KeepHidPackage';
#ifdef DisplaySigner
  if Action = 'Display' then Params := Params + ' -LocalSign';
#endif
#ifdef HidSigner
  if Action = 'Hid' then Params := Params + ' -LocalSign';
#endif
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
    if Output.StdOut[I] = 'LegacyInstall' then LegacyInstall := True;
    if Output.StdOut[I] = 'HostRunning' then RestoreHostPending := True;
    if Pos('UpgradeOwner=', Output.StdOut[I]) = 1 then UpgradeOwner := Copy(Output.StdOut[I], 14, MaxInt);
    if Pos('UpgradeTray=', Output.StdOut[I]) = 1 then UpgradeTray := Copy(Output.StdOut[I], 13, MaxInt);
    if Pos('UpgradeService=', Output.StdOut[I]) = 1 then UpgradeService := Copy(Output.StdOut[I], 16, MaxInt);
    if Output.StdOut[I] = 'LegacyListenerDisabled' then LegacyListenerDisabled := True;
    if (Output.StdOut[I] = 'VirtualHidRestart') or (Output.StdOut[I] = 'VirtualDisplayRestart') then begin
      if WizardSilent and ManagedDriver(Action) then begin
        if DriverUpgradeExitCode = 0 then DriverUpgradeExitCode := 3010;
      end else if Action = 'Hid' then
        SuppressibleMsgBox('Windows 需要重启后才能使用虚拟键鼠。可以先使用原有输入方式。', mbInformation, MB_OK, IDOK)
      else if Action = 'Display' then
        SuppressibleMsgBox('Windows 需要重启后才能使用虚拟屏。可以先使用原有显示器。', mbInformation, MB_OK, IDOK)
      else
        RestartForCleanup := True;
    end;
    if Output.StdOut[I] = 'VirtualHidShared' then
      SuppressibleMsgBox('已保留其他设备正在使用或已变更的虚拟键鼠驱动。', mbInformation, MB_OK, IDOK);
    if Output.StdOut[I] = 'VirtualDisplayShared' then
      SuppressibleMsgBox('已保留其他设备正在使用或已变更的虚拟屏驱动。', mbInformation, MB_OK, IDOK);
  end;
  for I := 0 to GetArrayLength(Output.StdErr) - 1 do Log(Output.StdErr[I]);
  if not Result and WizardSilent and ManagedDriver(Action) then begin
    Log('Automatic driver update failed: ' + Action);
    DriverUpgradeExitCode := 10;
    Exit;
  end;
  if not Result and (GetArrayLength(Output.StdErr) > 0) then begin
    Detail := LocalizedMaintenanceError(Output.StdErr[0], Code);
    if Action = 'Resume' then
      SuppressibleMsgBox('无人值守服务恢复失败。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else if Action = 'Firewall' then
      SuppressibleMsgBox('主程序已安装，防火墙规则未能更新。请检查 Windows 防火墙策略。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else if Action = 'Hid' then
      SuppressibleMsgBox('虚拟键鼠安装未完成。主程序仍可使用 Windows 输入。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else if Action = 'Display' then
      SuppressibleMsgBox('主程序已安装，虚拟屏驱动安装未完成。' + #13#10 + Detail, mbError, MB_OK, IDOK)
    else
      SuppressibleMsgBox(Detail, mbError, MB_OK, IDOK);
  end else if not Result and (Action = 'Resume') then
    SuppressibleMsgBox('无法运行无人值守服务恢复脚本，请在被控机检查服务状态。', mbError, MB_OK, IDOK)
  else if not Result and (Action = 'Firewall') then
    SuppressibleMsgBox('主程序已安装，无法运行防火墙配置脚本。', mbError, MB_OK, IDOK)
  else if not Result and (Action = 'Hid') then
    SuppressibleMsgBox('无法运行虚拟键鼠安装脚本。主程序仍可使用 Windows 输入。', mbError, MB_OK, IDOK)
  else if not Result and (Action = 'Display') then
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
  LegacyInstall := False;
  if GetPackedVersion(ExpandConstant('{app}\Kivovik.exe'), OldVersion) and
    StrToVersion('{#Version}.0', NewVersion) and (ComparePackedVersion(OldVersion, NewVersion) > 0) then
  begin
    Result := '已安装更高版本的 Kivovik，无法使用此安装包降级。';
    Exit;
  end;
  ShowProgressText('正在准备安装文件…');
  ExtractTemporaryFile('Firewall.ps1');
  if IncludeDisplay or IncludeHid then begin
    ExtractTemporaryFile('VirtualDriver.ps1');
    ExtractTemporaryFile('VirtualDriverTrust.ps1');
  end;
  ExtractTemporaryFile('Upgrade.ps1');
  ExtractTemporaryFile('RuntimeFiles.txt');
  DetectPreviousInstall;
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
  FindObsoleteFiles;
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
  Unattended: Cardinal;
begin
  if CurStep = ssPostInstall then begin
    RestoreHostPending := False;
    WizardForm.PageDescriptionLabel.Caption := '正在应用所选设置，请稍候。';
    if LegacyInstall and not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Migrate') then
      RaiseException('旧版安装迁移未完成，请检查服务与程序目录后重新运行安装包。');
    if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'ClientAccess') then
      RaiseException('无法更新系统服务和托盘设置，请重新运行安装包。');
    if LooseQtInstall then begin
      ShowProgressText('正在清理旧版随附的界面资源…');
      RemoveLooseQtResources;
      if LegacyInstall then RemoveDir(PreviousDirectory);
    end;
    if (ObsoleteFiles <> nil) and (ObsoleteFiles.Count > 0) then
      RemoveMatchingFiles(ObsoleteDirectory, ObsoleteFiles, False);
    RemovePreviousUninstaller;
    // Include interrupted upgrades only after service paths and client access have been updated.
    RestoreHostPending := RegValueExists(HKLM64, 'SOFTWARE\KivovikService', 'SetupRestoreOwner')
      and RegQueryDWordValue(HKLM64, 'SOFTWARE\KivovikService', 'Unattended', Unattended)
      and (Unattended = 1);
    Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Firewall');
    if IncludeDisplay then
      Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Display');
    if IncludeHid then
      Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Hid');
    RegDeleteValue(HKLM64, 'SOFTWARE\Kivovik', 'ServiceDirectory');
    ResumeHost;
    if ResumeTray or not WizardSilent then ClientLaunchAllowed := OriginalUserIsStandard;
    if ResumeTray then begin
      ShowProgressText('正在恢复托盘程序…');
      RestoreTray;
    end;
    if UpgradeMode then ShowProgressText('正在完成升级…')
    else ShowProgressText('正在完成安装…');
  end;
end;

function GetCustomSetupExitCode: Integer;
begin
  Result := DriverUpgradeExitCode;
end;

procedure DeinitializeSetup;
begin
  ResumeHost;
  if UnchangedFiles <> nil then UnchangedFiles.Free;
  if ObsoleteFiles <> nil then ObsoleteFiles.Free;
end;

function UninstallNeedRestart: Boolean;
begin
  Result := RestartForCleanup;
end;

function KeepDriverPackage(const Kind, DeviceName: String): Boolean;
begin
  Result := ExpandConstant('{param:KEEP' + Uppercase(Kind) + '|0}') = '1';
  if not UninstallSilent and RegKeyExists(HKLM64, 'SOFTWARE\Kivovik.Virtual' + Kind) then
    Result := MsgBox('是否同时移除由 Kivovik 添加的' + DeviceName + '驱动包？' + #13#10 +
      '选“否”保留驱动包。其他设备使用的包始终保留。' + #13#10 +
      '卸载会移除本机自签证书。保留自签包可能阻止同版本重装，建议选择“是”。',
      mbConfirmation, MB_YESNO) = IDNO;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Action: String;
begin
  if CurUninstallStep = usUninstall then begin
    Action := 'Remove';
    KeepHidPackage := KeepDriverPackage('Hid', '虚拟键鼠');
    KeepDisplayPackage := KeepDriverPackage('Display', '虚拟屏');
    if not UninstallSilent then
      if MsgBox('同时删除当前帐户的 Kivovik 设备身份、配对、设置、日志和缓存吗？' + #13#10 +
        '选“否”保留这些数据。开机访问授权始终移除。', mbConfirmation, MB_YESNO) = IDNO then
        Action := 'Keep';
    ShowProgressText('正在关闭 Kivovik…');
    RequestTrayExit;
    if not Maintenance(ExpandConstant('{app}\Maintenance.ps1'), Action) then
    begin
      SuppressibleMsgBox('清理失败，卸载已中止。请退出 Kivovik 后重试。', mbError, MB_OK, IDOK);
      Abort;
    end;
    ShowProgressText('正在卸载程序文件…');
  end;
end;
