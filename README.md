## Project overview

This repository contains a minimal user-space implementation of a block-based file system. The project was created as a learning exercise to get familiar with basic filesystem concepts such as sector-based storage, file metadata, and free-space management.

### Goals

- Implement a small (non-kernel) filesystem layer that communicates with a block device interface.
- Provide file operations such as create/open/read/write/close/delete alongside directory listing.
- Persist metadata and filesystem structures to a simulated block device (a file-backed disk in tests).

### Constraints and constants

The implementation is intentionally simple. The following constraints and constants are used in the project:

- `FILENAME_LEN_MAX` — maximum filename length (28 characters).
- `DIR_ENTRIES_MAX` — maximum number of files (128).
- `OPEN_FILES_MAX` — maximum number of open files at one time (8).
- `SECTOR_SIZE` — block sector size in bytes (512).
- `DEVICE_SIZE_MIN` and `DEVICE_SIZE_MAX` — min and max sizes the filesystem can handle (8 MiB and 1 GiB respectively).

### Interfaces

The filesystem API is provided by `CFileSystem`. The block device interface is available via `TBlkDev` and the file listing information via `TFile`. The assignment assumes these are defined by the test harness and should be used without modification.

`TBlkDev` includes:

- `m_Sectors` — number of sectors on the device.
- `m_Read(startSec, dst, cntSec)` — function pointer to read consecutive sectors into `dst`.
- `m_Write(startSec, src, cntSec)` — function pointer to write consecutive sectors from `src`.

It is expected that the filesystem implementation copies the provided `TBlkDev` into a member variable and uses it for all I/O operations.

### CFileSystem API

The `CFileSystem` class implements the filesystem behavior and provides the following methods:

- `createFs(dev)` — format the device; set up on-disk metadata and a free-chain of data sectors (works like `mkfs`).
- `mount(dev)` — mount an existing filesystem; read metadata from the device; return an instance.
- `umount()` — flush metadata and free resources; write metadata back to the device.
- `openFile(name, writeMode)` — open a file either for reading or writing; creating and truncating as needed when write mode is requested.
- `closeFile(fd)` — close the file descriptor.
- `readFile(fd, buffer, len)` — read up to `len` bytes from the file, returning the number of bytes actually read.
- `writeFile(fd, buffer, len)` — write up to `len` bytes into the file, and return the number of bytes written.
- `deleteFile(name)` — remove a file and release its sectors.
- `fileSize(name)` — return the size of the file or SIZE_MAX if it does not exist.
- `findFirst(TFile &file)` and `findNext(TFile &file)` — iterate files and provide their metadata.

### Implementation notes

- The filesystem stores a single 32-bit pointer at the beginning of each data sector that points to the next sector in a file's allocated chain.
- The directory is stored in fixed-length entries and serialized across contiguous sectors right after sector 0, which stores the disk metadata.
- Allocation is simple: free sectors form a singly-linked list of free sector indices. When a sector is allocated, it is taken from the head. When a sector is freed, it becomes the new head.