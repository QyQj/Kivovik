[Setup]
AppId=Kivovik
AppName=Kivovik
AppVersion={#Version}
AppPublisher=QyQj
AppPublisherURL=https://github.com/QyQj/Kivovik
AppUpdatesURL=https://github.com/QyQj/Kivovik/releases
DefaultDirName={commonpf64}\Kivovik.Startup
DisableDirPage=yes
UsePreviousAppDir=no
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\Kivovik.exe
SetupIconFile=..\..\assets\Kivovik.ico
VersionInfoProductName=Kivovik
VersionInfoProductVersion={#Version}
VersionInfoProductTextVersion={#Version}
VersionInfoVersion={#Version}
OutputDir={#Output}
OutputBaseFilename=Kivovik-{#Version}-windows-x64-setup
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
PrivilegesRequired=admin
MinVersion=10.0
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
CloseApplications=no
SetupMutex=Global\KivovikSetup
UninstallDisplayName=Kivovik

[Languages]
#ifdef Chinese
Name: "zh"; MessagesFile: "compiler:Default.isl,{#Chinese}"
#endif
Name: "en"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "virtualdisplay"; Description: "安装虚拟屏驱动 MttVDD 26.12.3（可选，已有驱动请勿勾选）"; Flags: unchecked
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "VirtualDisplay.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Driver}\MttVDD.inf"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\MttVDD.cat"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\MttVDD.dll"; DestDir: "{tmp}\MttVDD"; Tasks: virtualdisplay; Flags: deleteafterinstall
Source: "{#Driver}\LICENSE.txt"; DestDir: "{app}\licenses"; DestName: "MttVDD.txt"; Flags: ignoreversion
Source: "Maintenance.ps1"; Flags: dontcopy
Source: "Maintenance.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "Update.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{commonprograms}\Kivovik\Kivovik"; Filename: "{app}\Kivovik.exe"
Name: "{commonprograms}\Kivovik\Kivovik - 检查更新"; Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File ""{app}\Update.ps1"""; IconFilename: "{app}\Kivovik.exe"; WorkingDir: "{app}"
Name: "{commondesktop}\Kivovik"; Filename: "{app}\Kivovik.exe"; Tasks: desktopicon

[UninstallDelete]
Type: dirifempty; Name: "{app}"

[Code]
var
  RestartForCleanup: Boolean;
  HostRunning: Boolean;

function Maintenance(Script, Action: String): Boolean;
var
  Code: Integer;
  Output: TExecOutput;
  I: Integer;
  Params: String;
begin
  Params := '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + Script + '" ' + Action;
  if Action = 'Driver' then Params := Params + ' "' + ExpandConstant('{tmp}\MttVDD') + '"';
  Result := ExecAndCaptureOutput(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    Params,
    ExpandConstant('{sys}'), SW_HIDE, ewWaitUntilTerminated, Code, Output);
  if Result and ((Action = 'Remove') or (Action = 'Keep')) and (Code = 3010) then
    RestartForCleanup := True
  else
    Result := Result and (Code = 0);
  for I := 0 to GetArrayLength(Output.StdOut) - 1 do begin
    Log(Output.StdOut[I]);
    if Output.StdOut[I] = 'HostRunning' then HostRunning := True;
    if Output.StdOut[I] = 'DisplayShared' then
      SuppressibleMsgBox('已保留其他设备正在使用或已变更的虚拟屏驱动和配置。', mbInformation, MB_OK, IDOK);
  end;
  for I := 0 to GetArrayLength(Output.StdErr) - 1 do Log(Output.StdErr[I]);
  if not Result and (GetArrayLength(Output.StdErr) > 0) then
    SuppressibleMsgBox(Output.StdErr[0], mbError, MB_OK, IDOK);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  OldVersion, NewVersion: Int64;
begin
  if CompareText(ExpandConstant('{app}'), ExpandConstant('{commonpf64}\Kivovik.Startup')) <> 0 then
  begin
    Result := 'Kivovik requires its protected Program Files directory.';
    Exit;
  end;
  if GetPackedVersion(ExpandConstant('{app}\Kivovik.exe'), OldVersion) and
    StrToVersion('{#Version}.0', NewVersion) and (ComparePackedVersion(OldVersion, NewVersion) > 0) then
  begin
    Result := 'A newer version of Kivovik is already installed.';
    Exit;
  end;
  ExtractTemporaryFile('Maintenance.ps1');
  if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Prepare') then Result := '请退出 Kivovik 并检查服务及目录权限后重试。';
end;

procedure ResumeHost;
begin
  if HostRunning then begin
    HostRunning := False;
    if not Maintenance(ExpandConstant('{tmp}\Maintenance.ps1'), 'Resume') then
      SuppressibleMsgBox('无法恢复 Kivovik 服务，请检查服务状态。', mbError, MB_OK, IDOK);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then begin
    ResumeHost;
    if WizardIsTaskSelected('virtualdisplay') then
      if not Maintenance(ExpandConstant('{app}\Maintenance.ps1'), 'Driver') then
        SuppressibleMsgBox('主程序已安装，虚拟屏驱动未安装。请检查现有配置和 Windows 发布者信任。', mbError, MB_OK, IDOK);
  end;
end;

procedure DeinitializeSetup;
begin
  ResumeHost;
end;

function UninstallNeedRestart: Boolean;
begin
  Result := RestartForCleanup;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Action: String;
begin
  if CurUninstallStep = usUninstall then begin
    Action := 'Remove';
    if not UninstallSilent then
      if MsgBox('同时删除当前账户的配对身份（含便携版及旧版 EjyRDP 共用的配对）、安装目录下的设置、日志和本机缓存吗？' + #13#10 +
        '选“否”保留这些数据。开机访问授权始终移除。', mbConfirmation, MB_YESNO) = IDNO then
        Action := 'Keep';
    if not Maintenance(ExpandConstant('{app}\Maintenance.ps1'), Action) then
    begin
      SuppressibleMsgBox('清理失败，卸载已中止。请退出 Kivovik 并检查权限后重试。', mbError, MB_OK, IDOK);
      Abort;
    end;
  end;
end;
