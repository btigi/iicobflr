# COB compressed-folder shell extension

`iicobflr.dll` is a native x64 Explorer shell extension. Double-click an Ascendancy `.cob` archive and Explorer opens it as a folder, including virtual subfolders. Files can be copied out and opened, though the archive is read-only; nothing inside it can be added, replaced, deleted, or renamed.

The Explorer plumbing comes from the [`iiFolder`](https://github.com/btigi/iiFolder) git submodule, checked out at `src\iifolder`. `iicobpiflr` keeps the COB format and this read-only host. 

## Limits

- Names must fit in 50 bytes. Longer names are skipped and reported, not truncated.
- Columns are Name, Type, and Size, as the COB format has no timestamps for stored files.
- Deletion is permanent.
- A write rewrites the whole file through a temp file and `ReplaceFile`.
- x64 Explorer only. 32-bit file dialogs cannot browse inside these archives.

## Build

`src\iifolder` is a git submodule of https://github.com/btigi/iiFolder. After a clone, run `git submodule update --init` from this folder before building.

From this folder, with Visual Studio 18 (toolset v145):

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe | Select-Object -First 1
& $msbuild src\iicobflr.sln /p:Configuration=Release /p:Platform=x64
```
## Install

1. Copy `src\bin\x64\Release\iicobflr.dll` to a permanent directory; Explorer keeps the DLL loaded from the registered path, so registering the build output locks it against the next rebuild.

2. Register the x64 DLL with the 64-bit `regsvr32`.
A normal prompt registers the extension for your user, an elevated prompt registers the extension for all users.

```bat
C:\Windows\System32\regsvr32.exe "C:\path\to\iicobflr.dll"
```

3. Restart Explorer (Task Manager → Windows Explorer → Restart), or sign out and back in.

Note: Windows can ignore file association registration via the protected UserChoice key. If this occurs, use Settings → Apps → Default apps → Choose defaults by file type, or use Open with and choose Always, setting the application to **COB Archive**.

## Uninstall

```bat
C:\Windows\System32\regsvr32.exe /u "C:\path\to\iicobflr.dll"
```

Restart Explorer afterward.

## Licencing

iicobflr is licensed under the MIT license. Full licence details are available in LICENCE.md