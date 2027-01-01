function FindWindowEx(Parent, After: HWND; ClassName: String; Title: THandle): HWND;
  external 'FindWindowExW@user32.dll stdcall';
function GetWindowThreadProcessId(Window: HWND; var ProcessId: Cardinal): Cardinal;
  external 'GetWindowThreadProcessId@user32.dll stdcall';
function OpenProcess(Access: Cardinal; Inherit: Boolean; ProcessId: Cardinal): THandle;
  external 'OpenProcess@kernel32.dll stdcall';
function QueryFullProcessImageName(Process: THandle; Flags: Cardinal; Filename: String; var Size: Cardinal): Boolean;
  external 'QueryFullProcessImageNameW@kernel32.dll stdcall';
function CloseHandle(Handle: THandle): Boolean;
  external 'CloseHandle@kernel32.dll stdcall';

procedure GetSystemTimeAsFileTime(var FileTime: Int64);
  external 'GetSystemTimeAsFileTime@kernel32.dll stdcall';
function GetExitCodeProcess(Process: THandle; var Code: Cardinal): Boolean;
  external 'GetExitCodeProcess@kernel32.dll stdcall';

procedure MarkUpgrade(const Id: String);
var
  Stamp: Int64;
begin
  if Id = '' then Exit;
  GetSystemTimeAsFileTime(Stamp);
  if not RegWriteStringValue(HKLM64, 'SOFTWARE\Kivovik', 'Upgrade' + Id, IntToStr(Stamp)) then
    RaiseException('无法通知正在运行的 Kivovik 准备升级。');
end;

procedure FinishUpgradeStop;
var
  Code: Cardinal;
begin
  if UpgradeTray <> '' then RegDeleteValue(HKLM64, 'SOFTWARE\Kivovik', 'Upgrade' + UpgradeTray);
  if UpgradeService <> '' then RegDeleteValue(HKLM64, 'SOFTWARE\Kivovik', 'Upgrade' + UpgradeService);
  if UpgradeProcess <> 0 then begin
    if GetExitCodeProcess(UpgradeProcess, Code) and (Code = $4B56) then ResumeTray := True;
    CloseHandle(UpgradeProcess);
    UpgradeProcess := 0;
  end;
end;

function OriginalUserIsStandard: Boolean;
var
  Code: Integer;
begin
  // Explicitly elevated setup has no unelevated token for runasoriginaluser.
  Result := ExecAsOriginalUser(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -NonInteractive -Command "if ([Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { exit 1 } else { exit 0 }"',
    ExpandConstant('{sys}'), SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;

function CanLaunchClient: Boolean;
begin
  Result := ClientLaunchAllowed;
end;

procedure RestoreTray;
var
  Code: Integer;
begin
  if (UpgradeOwner <> '') and (not ClientLaunchAllowed or not ExecAsOriginalUser(ExpandConstant('{app}\Kivovik.exe'),
      '--after-upgrade ' + UpgradeOwner, ExpandConstant('{app}'), SW_HIDE, ewNoWait, Code)) then
    SuppressibleMsgBox('请在原用户桌面重新启动 Kivovik 以恢复远控。', mbError, MB_OK, IDOK);
end;

const
  PROCESS_QUERY_LIMITED_INFORMATION = $1000;
  WM_ENDSESSION = $0016;
  ENDSESSION_CLOSEAPP = 1;

procedure RequestInstanceExit(Tray: HWND);
var
  Process: THandle;
  ProcessId, Size: Cardinal;
  Filename: String;
begin
  if GetWindowThreadProcessId(Tray, ProcessId) = 0 then Exit;
  Process := OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, ProcessId);
  if Process = 0 then Exit;
  try
    Size := 32768;
    SetLength(Filename, Size);
    if not QueryFullProcessImageName(Process, 0, Filename, Size) then Exit;
    SetLength(Filename, Size);
    if (CompareText(Filename, ExpandConstant('{app}\Kivovik.exe')) <> 0) and
       ((PreviousDirectory = '') or (CompareText(Filename, AddBackslash(PreviousDirectory) + 'Kivovik.exe') <> 0)) then Exit;
    // The hidden tray window already handles this notification in 0.6.0 and 0.6.1.
    if PostMessage(Tray, WM_ENDSESSION, 1, ENDSESSION_CLOSEAPP) then begin
      Log('Requested Kivovik tray exit: ' + Filename);
      if (UpgradeProcess = 0) and (IntToStr(ProcessId) = UpgradeTray) then begin
        UpgradeProcess := Process;
        Process := 0;
      end;
    end;
  finally
    if Process <> 0 then CloseHandle(Process);
  end;
end;

procedure RequestTrayExit;
var
  Tray, NextTray: HWND;
begin
  Tray := FindWindowEx(0, 0, 'Kivovik.Tray', 0);
  while Tray <> 0 do begin
    NextTray := FindWindowEx(0, Tray, 'Kivovik.Tray', 0);
    RequestInstanceExit(Tray);
    Tray := NextTray;
  end;
end;

function GetFileAttributes(Filename: String): Cardinal;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function PlainResourcePath(Filename: String): Boolean;
begin
  Result := False;
  // Missing paths and reparse points, including junctions above qml, are never cleanup targets.
  while Length(Filename) > 3 do begin
    if (GetFileAttributes(Filename) and $400) <> 0 then Exit;
    Filename := ExtractFileDir(Filename);
  end;
  Result := True;
end;

function PreviousDesktopIcon(const Filename: String): Boolean;
var
  Shell, Shortcut: Variant;
begin
  Result := False;
  if (PreviousUninstaller = '') or not FileExists(Filename) or not PlainResourcePath(Filename) then Exit;
  try
    Shell := CreateOleObject('WScript.Shell');
    Shortcut := Shell.CreateShortcut(Filename);
    Result := (CompareText(Shortcut.TargetPath, AddBackslash(PreviousDirectory) + 'Kivovik.exe') = 0)
      and (Shortcut.Arguments = '');
  except
    Log('Keeping desktop shortcut ' + Filename + ': ' + GetExceptionMessage);
  end;
end;

function LegacyLogDirectory: String;
begin
  Result := ExpandConstant('{#LegacyMachineDir}\Uninstall-') + GetMD5OfUnicodeString(Lowercase(PreviousDirectory));
end;

procedure DetectPreviousInstall;
var
  Location, Product, Uninstaller, Folder, ServiceDirectory, OldLog: String;
begin
  PreviousUninstaller := '';
  LooseQtInstall := False;
  FullMachineInstall := False;
  if (PreviousDirectory = '') or
     not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
       'InstallLocation', Location) or (CompareText(RemoveBackslashUnlessRoot(Location), PreviousDirectory) <> 0) or
     not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
       'DisplayName', Product) or (Product <> 'Kivovik') or
     not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
       'UninstallString', Uninstaller) then Exit;
  Uninstaller := RemoveQuotes(Uninstaller);
  Folder := ExtractFileDir(Uninstaller);
  if (CompareText(ExtractFileName(Uninstaller), 'unins000.exe') <> 0) or
     not PlainResourcePath(PreviousDirectory + '\Kivovik.exe') or not FileExists(PreviousDirectory + '\Kivovik.exe') or
     not PlainResourcePath(Uninstaller) or not FileExists(Uninstaller) or
     not PlainResourcePath(ChangeFileExt(Uninstaller, '.dat')) or not FileExists(ChangeFileExt(Uninstaller, '.dat')) then Exit;

  if CompareText(Folder, PreviousDirectory) = 0 then
    LooseQtInstall := True
  else if CompareText(Folder, PreviousDirectory + '\Uninstall') <> 0 then begin
    OldLog := LegacyLogDirectory;
    if ((CompareText(Folder, OldLog) <> 0) and (CompareText(Folder, OldLog + '-qrc') <> 0) and
        (CompareText(Folder, OldLog + '-core') <> 0)) or
       not RegQueryStringValue(HKLM64, 'SOFTWARE\Kivovik', 'ServiceDirectory', ServiceDirectory) or
       (CompareText(ServiceDirectory, ExpandConstant('{#LegacyMachineDir}')) <> 0) then Exit;
    LooseQtInstall := CompareText(Folder, OldLog) = 0;
    FullMachineInstall := True;
  end;
  PreviousUninstaller := Uninstaller;
end;

function HasUninstallLog: Boolean;
begin
  Result := (PreviousUninstaller <> '') and
    (CompareText(ExtractFileDir(PreviousUninstaller), ExpandConstant('{app}\Uninstall')) = 0);
end;

procedure RemovePreviousUninstaller;
var
  Folder, Machine: String;
begin
  if (PreviousUninstaller = '') or HasUninstallLog or not PlainResourcePath(PreviousUninstaller) or
     not PlainResourcePath(ChangeFileExt(PreviousUninstaller, '.dat')) then Exit;
  Folder := ExtractFileDir(PreviousUninstaller);
  if PlainResourcePath(ChangeFileExt(PreviousUninstaller, '.msg')) then DeleteFile(ChangeFileExt(PreviousUninstaller, '.msg'));
  DeleteFile(ChangeFileExt(PreviousUninstaller, '.dat'));
  DeleteFile(PreviousUninstaller);
  if CompareText(Folder, PreviousDirectory) <> 0 then RemoveDir(Folder);
  if LegacyInstall then RemoveDir(PreviousDirectory);
  if FullMachineInstall then begin
    Machine := ExpandConstant('{#LegacyMachineDir}');
    if PlainResourcePath(Machine + '\KivovikHid') then RemoveDir(Machine + '\KivovikHid');
    if PlainResourcePath(Machine + '\networkinformation') then RemoveDir(Machine + '\networkinformation');
    if (CompareText(Folder, LegacyLogDirectory + '-core') <> 0) and PlainResourcePath(Machine + '\platforms') then
      RemoveDir(Machine + '\platforms');
    if PlainResourcePath(Machine + '\tls') then RemoveDir(Machine + '\tls');
    RemoveDir(Machine);
  end;
end;

procedure FindUnchangedFiles;
var
  I, Separator: Integer;
  Entry, Filename: String;
begin
  if UnchangedFiles <> nil then UnchangedFiles.Clear;
  // A portable or older client-side uninstaller cannot own entries skipped by the new installer.
  if not HasUninstallLog then Exit;
  if UnchangedFiles = nil then UnchangedFiles := TStringList.Create;
  UnchangedFiles.Sorted := False;
  UnchangedFiles.LoadFromFile(ExpandConstant('{tmp}\RuntimeFiles.txt'));
  // Inno evaluates each Check more than once. Read the installed files only once.
  for I := UnchangedFiles.Count - 1 downto 0 do begin
    Entry := UnchangedFiles[I];
    Separator := Pos('|', Entry);
    Filename := AddBackslash(ExpandConstant('{app}')) + Copy(Entry, 1, Separator - 1);
    if FileExists(Filename) and
       (CompareText(GetMD5OfFile(Filename), Copy(Entry, Separator + 1, MaxInt)) = 0) then
      UnchangedFiles[I] := Filename
    else
      UnchangedFiles.Delete(I);
  end;
  UnchangedFiles.Sorted := True;
  Log('Unchanged application files: ' + IntToStr(UnchangedFiles.Count));
end;

function NeedsUpdate: Boolean;
begin
  Result := (UnchangedFiles = nil) or (UnchangedFiles.IndexOf(ExpandConstant(CurrentFilename)) < 0);
end;

function ExistingTarget: Boolean;
begin
  Result := ((PreviousDirectory <> '') and (CompareText(PreviousDirectory, WizardDirValue) = 0)) or
    FileExists(AddBackslash(WizardDirValue) + 'Kivovik.exe');
end;

procedure InitializeWizard;
begin
  InstallCaption := WizardForm.Caption;
  InstallTasksLabel := WizardForm.SelectTasksLabel.Caption;
  UpgradeMode := (PreviousDirectory <> '') or ExistingTarget;
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  // Keep the directory page reachable via "Change location" on the upgrade page.
  Result := ((PageID = wpSelectDir) and (WizardForm.CurPageID <> wpSelectTasks) and UpgradeMode) or
    ((PageID = wpReady) and UpgradeMode);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = wpSelectDir) and not ExistingTarget and DirExists(WizardDirValue) then
    Result := SuppressibleMsgBox(FmtMessage(SetupMessage(msgDirExists), [WizardDirValue]),
      mbConfirmation, MB_YESNO, IDYES) = IDYES;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpSelectTasks then begin
    if not TasksInitialized then begin
      TasksInitialized := True;
      if StartupEnabled then WizardSelectTasks('startup');
    end;
    UpgradeMode := (PreviousDirectory <> '') or ExistingTarget;
    if not UpgradeMode then begin
      WizardForm.Caption := InstallCaption;
      WizardForm.SelectTasksLabel.Caption := InstallTasksLabel;
    end;
  end;
  if (CurPageID = wpFinished) and not ClientLaunchAllowed and not WizardSilent then
    WizardForm.FinishedLabel.Caption := '安装完成。请在普通用户桌面打开 Kivovik。';
  if not UpgradeMode then Exit;
  WizardForm.Caption := '升级 Kivovik {#DisplayVersion}';
  if CurPageID = wpSelectTasks then begin
    WizardForm.PageNameLabel.Caption := '升级 Kivovik';
    WizardForm.PageDescriptionLabel.Caption := '升级期间连接会暂时中断。首次切换到单目录版时，两端都需升级并重新配对。';
    if (PreviousDirectory <> '') and (CompareText(PreviousDirectory, WizardDirValue) <> 0) then
      WizardForm.SelectTasksLabel.Caption := '完整安装并更新服务路径到 ' + WizardDirValue
    else
      WizardForm.SelectTasksLabel.Caption := '原地升级到 ' + WizardDirValue;
    WizardForm.BackButton.Caption := '更改位置(&B)';
    WizardForm.NextButton.Caption := '升级(&U)';
  end else if CurPageID = wpSelectDir then begin
    WizardForm.PageNameLabel.Caption := '更改升级位置';
    WizardForm.PageDescriptionLabel.Caption := '选择新目录后，所有程序和服务将从新目录运行。';
  end else if CurPageID = wpPreparing then begin
    WizardForm.PageNameLabel.Caption := '准备升级 Kivovik';
    WizardForm.PageDescriptionLabel.Caption := '正在准备升级，请稍候。';
  end else if CurPageID = wpInstalling then begin
    WizardForm.PageNameLabel.Caption := '正在升级 Kivovik';
    WizardForm.PageDescriptionLabel.Caption := '正在更新程序文件和配置，请稍候。';
  end else if CurPageID = wpFinished then begin
    WizardForm.FinishedHeadingLabel.Caption := 'Kivovik 升级完成';
    if LegacyListenerDisabled then
      WizardForm.FinishedLabel.Caption := '旧版开机访问已停用。如需无人值守，请在连接页依次开启“允许本机被控制”和“无人值守”。'
    else if not ClientLaunchAllowed then
      WizardForm.FinishedLabel.Caption := '升级完成。请在普通用户桌面打开 Kivovik。'
    else
      WizardForm.FinishedLabel.Caption := '已将 Kivovik 升级到 {#DisplayVersion}。单击“完成”退出向导。';
  end;
end;
