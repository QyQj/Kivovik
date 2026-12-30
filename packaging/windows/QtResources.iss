function GetFileAttributes(Filename: String): Cardinal;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function HasLooseQtInstall: Boolean;
var
  Location, Product: String;
begin
  Result := False;
  if (PreviousDirectory = '') or (PreviousUninstaller = '') then Exit;
  if not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
       'InstallLocation', Location) or (CompareText(RemoveBackslashUnlessRoot(Location), PreviousDirectory) <> 0) or
     not RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Kivovik_is1',
       'DisplayName', Product) or (Product <> 'Kivovik') then Exit;
  // Pre-split installations kept their log beside the client. Preview 3 used a path-specific machine log.
  if (CompareText(PreviousUninstaller, PreviousDirectory + '\unins000.exe') <> 0) and
     (CompareText(PreviousUninstaller, LogDirectory(PreviousDirectory) + '\unins000.exe') <> 0) then Exit;
  Result := FileExists(PreviousDirectory + '\Kivovik.exe') and FileExists(PreviousUninstaller)
    and FileExists(ChangeFileExt(PreviousUninstaller, '.dat'));
end;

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

procedure RemoveLooseQtResources;
var
  Files: TStringList;
  I, Separator, Removed: Integer;
  Entry, Relative, Filename, Folder: String;
begin
  Files := TStringList.Create;
  try
    Files.LoadFromFile(ExpandConstant('{tmp}\QtResources.txt'));
    Removed := 0;
    for I := 0 to Files.Count - 1 do begin
      Entry := Files[I];
      Separator := Pos('|', Entry);
      Relative := Copy(Entry, 1, Separator - 1);
      if (Copy(Relative, 1, 4) <> 'qml\') or (Pos('..', Relative) <> 0) or
         PathHasInvalidCharacters(Relative, False) then Continue;
      Filename := PreviousDirectory + '\' + Relative;
      if not PlainResourcePath(Filename) or not FileExists(Filename) then Continue;
      try
        if CompareText(GetMD5OfFile(Filename), Copy(Entry, Separator + 1, MaxInt)) <> 0 then Continue;
        if not DeleteFile(Filename) then begin
          Log('Kept busy Qt resource: ' + Filename);
          Continue;
        end;
        Removed := Removed + 1;
        Folder := ExtractFileDir(Filename);
        while (Length(Folder) > Length(PreviousDirectory)) and RemoveDir(Folder) do
          Folder := ExtractFileDir(Folder);
      except
        Log('Kept Qt resource: ' + Filename + ' (' + GetExceptionMessage + ')');
      end;
    end;
    Log('Removed matching legacy Qt resources: ' + IntToStr(Removed));
  finally
    Files.Free;
  end;
end;
