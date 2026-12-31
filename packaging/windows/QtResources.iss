function LegacyFileDigest(const Filename: String): String;
begin
  Result := '';
  if not PlainResourcePath(Filename) or not FileExists(Filename) then Exit;
  try
    Result := GetMD5OfFile(Filename);
  except
    Log('Cannot compare legacy file: ' + Filename + ' (' + GetExceptionMessage + ')');
  end;
end;

procedure FindObsoleteFiles;
var
  I: Integer;
  Manifest, Relative, Digest: String;
begin
  if ObsoleteFiles = nil then ObsoleteFiles := TStringList.Create;
  ObsoleteFiles.Clear;
  if PreviousUninstaller = '' then Exit;
  if FullMachineInstall then begin
    ObsoleteDirectory := ExpandConstant('{#LegacyMachineDir}');
    if CompareText(ExtractFileDir(PreviousUninstaller), LegacyLogDirectory + '-core') = 0 then
      Manifest := 'LegacyCoreFiles.txt'
    else
      Manifest := 'LegacyMachineFiles.txt';
    ExtractTemporaryFile(Manifest);
    ObsoleteFiles.LoadFromFile(ExpandConstant('{tmp}\') + Manifest);
  end else begin
    // Only the original single-directory package shipped the three separate driver scripts.
    if (CompareText(ExtractFileDir(PreviousUninstaller), PreviousDirectory + '\Uninstall') <> 0) or
       FileExists(PreviousDirectory + '\VirtualDriver.ps1') or FileExists(PreviousDirectory + '\VirtualDriverTrust.ps1') or
       not FileExists(PreviousDirectory + '\VirtualDisplay.ps1') then Exit;
    ObsoleteDirectory := PreviousDirectory;
    ObsoleteFiles.Add('VirtualDisplay.ps1');
    ObsoleteFiles.Add('VirtualHid.ps1');
    ObsoleteFiles.Add('VirtualHidTrust.ps1');
  end;
  // Only the service executables and maintenance scripts had no matching client copy.
  for I := ObsoleteFiles.Count - 1 downto 0 do begin
    Relative := ObsoleteFiles[I];
    Digest := '';
    if (Relative <> '') and (Pos('..', Relative) = 0) and not PathHasInvalidCharacters(Relative, False) then begin
      Digest := LegacyFileDigest(ObsoleteDirectory + '\' + Relative);
      if (Digest <> '') and (Relative <> 'KivovikService.exe') and (Relative <> 'KivovikWorker.exe') and
         (Relative <> 'KivovikStream.exe') and (ExtractFileExt(Relative) <> '.ps1') and
         (Digest <> LegacyFileDigest(PreviousDirectory + '\' + Relative)) then Digest := '';
    end;
    if Digest <> '' then
      ObsoleteFiles[I] := Relative + '|' + Digest
    else
      ObsoleteFiles.Delete(I);
  end;
end;

procedure RemoveMatchingFiles(const Directory: String; Files: TStringList; QmlOnly: Boolean);
var
  I, Separator, Removed: Integer;
  Entry, Relative, Filename, Folder: String;
begin
  Removed := 0;
  for I := 0 to Files.Count - 1 do begin
    Entry := Files[I];
    Separator := Pos('|', Entry);
    Relative := Copy(Entry, 1, Separator - 1);
    if (Separator < 2) or (QmlOnly and (Copy(Relative, 1, 4) <> 'qml\')) or (Pos('..', Relative) <> 0) or
       PathHasInvalidCharacters(Relative, False) then Continue;
    Filename := Directory + '\' + Relative;
    if (Length(Entry) - Separator <> 32) or
       (CompareText(LegacyFileDigest(Filename), Copy(Entry, Separator + 1, MaxInt)) <> 0) then Continue;
    if not DeleteFile(Filename) then begin
      Log('Kept busy legacy file: ' + Filename);
      Continue;
    end;
    Removed := Removed + 1;
    Folder := ExtractFileDir(Filename);
    while (Length(Folder) > Length(Directory)) and RemoveDir(Folder) do
      Folder := ExtractFileDir(Folder);
  end;
  Log('Removed matching legacy files from ' + Directory + ': ' + IntToStr(Removed));
end;

procedure RemoveLooseQtResources;
var
  Files: TStringList;
begin
  Files := TStringList.Create;
  try
    Files.LoadFromFile(ExpandConstant('{tmp}\QtResources.txt'));
    RemoveMatchingFiles(PreviousDirectory, Files, True);
  finally
    Files.Free;
  end;
end;
