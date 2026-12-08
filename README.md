# VMA Extract

Extracts disk images and config files from Proxmox VMA backups: plain `.vma`, `.vma.zst` and `.vma.gz`. Compressed backups are decompressed as they are read, so no temporary `.vma` is needed. This is a C++17 port of `vma.py`, with a native Win32 GUI and a command line version.

## Build (MSYS2 UCRT64)

    pacman -S --needed mingw-w64-ucrt-x86_64-gcc make mingw-w64-ucrt-x86_64-zstd mingw-w64-ucrt-x86_64-zlib
    make

Output:

- `vmaextract-gui.exe`: Win32 GUI
- `vmaextract.exe`: command line version

Both are statically linked, zstd and zlib included, so no DLLs need to ship with them.

## GUI

- The look follows LeanMD: the same light and dark palettes (following the Windows app theme and high contrast), the system UI font, panel header strips and a bottom status strip with progress. Corners are square.
- Pick the `.vma` file and the destination folder with the Browse buttons, or drop a file or folder on the window.
- Picking a backup fills in the destination and reads the backup straight away. A typed or pasted path is read when you press Enter or leave the field.
- Backup contents lists the disks and config files. Double-click a config file to view it.
- Extract runs on a background thread and shows progress, speed and time left. You can cancel at any time.

## Icon and resources

`res/vmaextract-logo.svg` is the 64 unit master mark (LeanMD blue, square cut). `tools/make_icon.py` rebuilds `res/vmaextract-app.ico` from it at the same ten sizes LeanMD uses; it needs Pillow and is not part of the build. `res/vmaextract.rc` holds the icon, manifest and version info for both executables.

## Command line

    vmaextract [-v] [-f] [--skip-hash] backup.vma.zst outdir
    vmaextract --info backup.vma

## Differences from vma.py

- Disks are written as `<name>.raw` and sized exactly to the disk size. vma.py rounded each disk up to 64 KiB, or left it short when the tail was empty.
- Reads and writes use the native file API with 8 MiB buffers.
- Disk images are sparse files on NTFS (and Linux). Proxmox backs up running VMs, so data near the end of a disk can arrive first; a sparse file takes it at once, and all-zero regions use no disk space. On drives without sparse support (FAT32, exFAT) gaps are written as zeros, which can pause progress while it catches up.
- The destination folder may already exist. Only files that would be overwritten need `-f` or "Overwrite existing files".
- Names inside the backup are sanitized, so a crafted VMA cannot write outside the destination folder.
- `.vma.zst` and `.vma.gz` are read directly. `.vma.lzo` is detected and you are told to decompress it first. For compressed backups, progress is measured on the compressed file and error offsets refer to the uncompressed VMA stream.
- Truncated files, unknown device IDs and block count mismatches are reported with their file offset instead of failing an assert.
