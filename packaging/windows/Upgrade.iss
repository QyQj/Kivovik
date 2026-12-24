function GetWindowThreadProcessId(Window: HWND; var ProcessId: Cardinal): Cardinal;
  external 'GetWindowThreadProcessId@user32.dll stdcall';
function OpenProcess(Access: Cardinal; Inherit: Boolean; ProcessId: Cardinal): THandle;
  external 'OpenProcess@kernel32.dll stdcall';
function QueryFullProcessImageName(Process: THandle; Flags: Cardinal; Filename: String; var Size: Cardinal): Boolean;
  external 'QueryFullProcessImageNameW@kernel32.dll stdcall';
function CloseHandle(Handle: THandle): Boolean;
  external 'CloseHandle@kernel32.dll stdcall';

const
  PROCESS_QUERY_LIMITED_INFORMATION = $1000;
  WM_ENDSESSION = $0016;
  ENDSESSION_CLOSEAPP = 1;

procedure RequestTrayExit;
var
  Tray: HWND;
  Process: THandle;
  ProcessId, Size: Cardinal;
  Filename, InstalledDir: String;
begin
  Tray := FindWindowByClassName('Kivovik.Tray');
  if Tray = 0 then Exit;
  if GetWindowThreadProcessId(Tray, ProcessId) = 0 then Exit;
  Process := OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, ProcessId);
  if Process = 0 then Exit;
  try
    Size := 32768;
    SetLength(Filename, Size);
    if not QueryFullProcessImageName(Process, 0, Filename, Size) then Exit;
    SetLength(Filename, Size);
    InstalledDir := PreviousDirectory;
    if InstalledDir = '' then InstalledDir := ExpandConstant('{commonpf64}\Kivovik.Startup');
    if (CompareText(Filename, AddBackslash(InstalledDir) + 'Kivovik.exe') <> 0) and
       (CompareText(Filename, ExpandConstant('{app}\Kivovik.exe')) <> 0) then Exit;
    // The hidden tray window already handles this notification in 0.6.0 and 0.6.1.
    if PostMessage(Tray, WM_ENDSESSION, 1, ENDSESSION_CLOSEAPP) then
      Log('Requested Kivovik tray exit: ' + Filename);
  finally
    CloseHandle(Process);
  end;
end;

procedure FindUnchangedFiles;
var
  I, Separator: Integer;
  Entry, Filename: String;
begin
  if UnchangedFiles <> nil then UnchangedFiles.Clear;
  if (CompareText(PreviousDirectory, ExpandConstant('{app}')) <> 0) and
     not FileExists(ExpandConstant('{app}\Kivovik.exe')) then Exit;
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
  if (CurPageID = wpSelectTasks) and not WizardSilent and ListenerEnabled and
     not WizardIsTaskSelected('startup') then
    Result := MsgBox('关闭开机启动也会停用登录前的远程访问。是否继续？',
      mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES;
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
  if not UpgradeMode then Exit;
  WizardForm.Caption := '升级 Kivovik {#Version}';
  if CurPageID = wpSelectTasks then begin
    WizardForm.PageNameLabel.Caption := '升级 Kivovik';
    WizardForm.PageDescriptionLabel.Caption := '升级时会退出托盘程序并暂停服务，请先断开远程连接。';
    if (PreviousDirectory <> '') and (CompareText(PreviousDirectory, WizardDirValue) <> 0) then
      WizardForm.SelectTasksLabel.Caption := '完整安装并迁移原有设置到 ' + WizardDirValue
    else
      WizardForm.SelectTasksLabel.Caption := '保留配对和设置，原地升级到 ' + WizardDirValue;
    WizardForm.BackButton.Caption := '更改位置(&B)';
    WizardForm.NextButton.Caption := '升级(&U)';
  end else if CurPageID = wpSelectDir then begin
    WizardForm.PageNameLabel.Caption := '更改升级位置';
    WizardForm.PageDescriptionLabel.Caption := '选择新目录后，安装器会迁移原有设置。';
  end else if CurPageID = wpInstalling then
    WizardForm.PageNameLabel.Caption := '正在升级 Kivovik'
  else if CurPageID = wpFinished then begin
    WizardForm.FinishedHeadingLabel.Caption := 'Kivovik 升级完成';
    WizardForm.FinishedLabel.Caption := '已将 Kivovik 升级到 {#Version}。单击“完成”退出向导。';
  end;
end;
