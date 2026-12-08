# VMA Extract

Extracts disk images and config files from Proxmox VMA backups: plain `.vma`, `.vma.zst` and `.vma.gz`. Compressed backups are decompressed as they are read, so no temporary `.vma` is needed. This is a C++17 port of `vma.py`, with a native Win32 GUI and a command line version.

Original credit to: https://github.com/jancc/vma-extractor/tree/master

## Build (MSYS2 UCRT64)

    pacman -S --needed mingw-w64-ucrt-x86_64-gcc make mingw-w64-ucrt-x86_64-zstd mingw-w64-ucrt-x86_64-zlib
    make

Output:

- `vmaextract-gui.exe`: Win32 GUI
- `vmaextract.exe`: command line version

Both are statically linked, zstd and zlib included, so no DLLs need to ship with them.

## GUI

- Pick the `.vma` file and the destination folder with the Browse buttons, or drop a file or folder on the window.
- Picking a backup fills in the destination and reads the backup straight away. A typed or pasted path is read when you press Enter or leave the field.
- Backup contents lists the disks and config files. Double-click a config file to view it.
- Extract runs on a background thread and shows progress, speed and time left. You can cancel at any time.

![VMA Extract GUI](res/2026-12-08_125511.png)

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
