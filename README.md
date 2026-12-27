# DiskPack — fit files onto as few disks as possible

A small Windows program that takes a folder full of files and copies them into
`disk1`, `disk2`, … so that each folder fits on the chosen medium and as few
media as possible are used. Nothing is compressed or split.

A single small EXE, no installer, no extra DLLs. Written in plain C and WinAPI.

| File | For |
| --- | --- |
| `DiskPack.exe` | 32-bit, built for Windows 95 / NT 4.0 and later; also runs on 64-bit Windows |
| `DiskPack64.exe` | 64-bit, built for Windows XP x64 and later |

So far both have been tested on Windows 11 only, including the ANSI code path
used on Windows 95/98/Me.

## How to use it

1. Select the source folder and the destination folder.
2. Choose a medium: 5.25" and 3.5" floppies, ZIP, CD, DVD, Blu-ray or a custom size.
3. Optionally tick **Include subfolders** and **Create a report**, then press **Start**.
4. The program shows how many media are needed and asks before copying.

## How it works

- Originals are never changed or deleted; the program only copies and never
  overwrites anything.
- Files go directly into `disk1`, `disk2`, … without subfolders. If files with
  the same name meet on one disk, the later ones get a suffix such as ` (2)`.
  The report shows where each file came from.
- Capacity means space after formatting. Rounding to allocation units and the
  root directory limit of floppies and ZIP disks are taken into account, and
  some space is reserved for the file system on optical discs.
- For custom sizes 1 KB = 1024 B, 1 MB = 1024 KB, 1 GB = 1024 MB.
- Files larger than the medium are skipped and listed in the report.
- Empty folders are not carried over.

Packing uses First Fit Decreasing, a balanced variant, Minimum Bin Slack and
local search. The result is compared with a theoretical lower bound: when they
match, the program says that the number of media is the smallest possible.
Otherwise it keeps looking for a better arrangement for up to about 10 seconds.

## Building

Run `build.bat`. It needs Visual Studio 2017 or later with C++ x86/x64
support and builds both versions. `patch40.ps1` sets the subsystem version of the
32-bit one to 4.0, which Windows 95 requires
and current linkers refuse to write.

`DiskPack.exe /ansi` forces the Windows 95/98/Me code path, for testing.

## License

MIT, see [LICENSE](LICENSE).
