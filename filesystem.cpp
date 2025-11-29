#ifndef __PROGTEST__
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cassert>
#include <functional>

/*
 * Filesystem Learning Project
 * --------------------------
 * A small educational user-space filesystem designed for understanding
 * sector-based file storage and block allocation. This file contains a minimal
 * implementation of a chain-allocated sector-based filesystem.
 *
 * On-disk layout summary:
 *  - Sector 0: DiskInfo metadata (dataStartSector, firstFreeSector)
 *  - Sectors [1 .. dirSectors]: Directory table (array of File entries)
 *  - Remaining sectors: Data sectors containing file payloads
 *
 * Data sector layout:
 *  - The first 4 bytes (uint32_t) of every data sector store the index of the
 *    next sector in the file (0 means the end of the file chain).
 *  - Remaining bytes in the sector are file payload.
 *
 * General constraints:
 *  - Filesystem size: min 8MiB, max 1GiB
 *  - Filename length: max 28 bytes
 *  - Sector size: 512 bytes
 *  - Max open files: 8
 *  - Max files in the filesystem: 128
 */

constexpr int FILENAME_LEN_MAX = 28;
constexpr int DIR_ENTRIES_MAX = 128;
constexpr int OPEN_FILES_MAX = 8;
constexpr int SECTOR_SIZE = 512;
constexpr int DEVICE_SIZE_MAX = (1024 * 1024 * 1024);
constexpr int DEVICE_SIZE_MIN = (8 * 1024 * 1024);

struct TFile
{
    char m_FileName[FILENAME_LEN_MAX + 1];
    size_t m_FileSize;
};

struct TBlkDev
{
    size_t m_Sectors;
    std::function<size_t(size_t, void *, size_t)> m_Read;
    std::function<size_t(size_t, const void *, size_t)> m_Write;
};
#endif /* __PROGTEST__ */

struct File {
    char fileName[FILENAME_LEN_MAX + 1];
    size_t fileSize;
    unsigned int firstSector;
    bool isValidFile;
};

struct OpenFile
{
    bool isRead;
    bool isOpen;
    uint32_t position;
    uint32_t fileIndex;
    uint32_t lastSector;
    uint32_t lastSectorPos;
};

// `DiskInfo` stored in sector 0. It contains where the data region starts and
// a pointer to the first free sector for the free-sector chain.

struct DiskInfo
{
    uint32_t dataStartSector;
    uint32_t firstFreeSector;
    uint8_t padding[SECTOR_SIZE - (sizeof(uint32_t) * 3)];

    DiskInfo(uint32_t dataStart): dataStartSector(dataStart), firstFreeSector(dataStart) {
        memset(padding, 0, sizeof(padding));
    }
    DiskInfo() {}
};

class CFileSystem
{
public:
    CFileSystem() {
        dataStartSector = 0;
        firstFreeSector = 0;
        index = 0;
        
        memset(files, 0, sizeof(files));
        memset(openFiles, 0, sizeof(openFiles));
    }

    static bool createFs(const TBlkDev &dev) {
        // Create filesystem metadata on the device. Sets up DiskInfo in sector 0,
        // zeroes directory sectors and initializes the free-sector chain across
        // the remaining sectors.
        uint32_t dirSectors = (DIR_ENTRIES_MAX * sizeof(File) + SECTOR_SIZE - 1) / SECTOR_SIZE;
        uint32_t dataStartSector = 1 + dirSectors;

        if (dataStartSector >= dev.m_Sectors) {
            return false;
        }

        DiskInfo info = DiskInfo(dataStartSector);

        if (dev.m_Write(0, &info, 1) != 1) {
            return false;
        }

        uint8_t sectorBuffer[SECTOR_SIZE];
        memset(sectorBuffer, 0, SECTOR_SIZE);

        for (uint32_t i = 0; i < dirSectors; i++) {
            if (dev.m_Write(1 + i, sectorBuffer, 1) != 1) {
                return false;
            }
        }
        
        for (uint32_t sector = dataStartSector; sector < dev.m_Sectors - 1; sector++) {
            uint32_t nextSector = sector + 1;
            memset(sectorBuffer, 0, SECTOR_SIZE);
            memcpy(sectorBuffer, &nextSector, sizeof(uint32_t));
            
            if (dev.m_Write(sector, sectorBuffer, 1) != 1) {
                return false;
            }
        }
        
        uint32_t endOfList = 0;
        memset(sectorBuffer, 0, SECTOR_SIZE);
        memcpy(sectorBuffer, &endOfList, sizeof(uint32_t));
        
        if (dev.m_Write(dev.m_Sectors - 1, sectorBuffer, 1) != 1) {
            return false;
        }
        
        return true;
    }

    static CFileSystem *mount(const TBlkDev &dev) {
        // Mount an existing filesystem: read DiskInfo and directory entries
        // and return a new CFileSystem instance initialized to operate on
        // the device.
        if (dev.m_Sectors == 0) {
            return nullptr;
        }

        CFileSystem *fs = new CFileSystem();
        fs->blkDev = dev;

        DiskInfo info;
        if (dev.m_Read(0, &info, 1) != 1) {
            delete fs;
            return nullptr;
        }

        fs->dataStartSector = info.dataStartSector;
        fs->firstFreeSector = info.firstFreeSector;
        
        if (fs->dataStartSector == 0 || fs->dataStartSector >= dev.m_Sectors) {
            delete fs;
            return nullptr;
        }

        if (!fs->loadFiles(fs->files)) {
            delete fs;
            return nullptr;
        }

        return fs;
    }

    bool umount() {        
        // Unmount the filesystem: store on-disk metadata (DiskInfo) and
        // persist the directory table to the block device.
        DiskInfo info;
        info.dataStartSector = dataStartSector;
        info.firstFreeSector = firstFreeSector;
        memset(info.padding, 0, sizeof(info.padding));

        if (blkDev.m_Write(0, &info, 1) != 1) {
            return false;
        }

        if (!saveFiles(files)) {
            return false;
        }

        return true;
    }

    size_t fileSize(const char *fileName) {
        if (fileName == nullptr) {
            return SIZE_MAX;
        }
        
        for (size_t i = 0; i < DIR_ENTRIES_MAX; i++) {
            if (files[i].isValidFile && strncmp(fileName, files[i].fileName, FILENAME_LEN_MAX) == 0) {
                return files[i].fileSize;
            }
        }
        return SIZE_MAX;
    }

    int openFile(const char *fileName, bool writeMode) {
        // Open a file by name. If writeMode is true, the file is created if
        // missing or truncated if it exists. If false, the file is opened for
        // reading and must already exist.
        int fd = -1;
        for (int i = 0; i < OPEN_FILES_MAX; i++) {
            if (!openFiles[i].isOpen) {
                fd = i;
                break;
            }
        }
        
        if (fd == -1) {
            return -1;
        }
        
        size_t fileIndex = findName(fileName);
        
        if (writeMode) {
            if (fileIndex == (size_t)-1) {
                size_t freeFile = -1;
                for (size_t i = 0; i < DIR_ENTRIES_MAX; i++) {
                    if (!files[i].isValidFile) {
                        freeFile = i;
                        break;
                    }
                }
                
                if (freeFile == (size_t)-1) {
                    return -1;
                }
                
                strncpy(files[freeFile].fileName, fileName, FILENAME_LEN_MAX);
                files[freeFile].fileSize = 0;
                files[freeFile].firstSector = 0;
                files[freeFile].isValidFile = true;
                fileIndex = freeFile;
            } else {
                uint32_t firstSector = files[fileIndex].firstSector;
                if (firstSector != 0) {
                    uint8_t buffer[SECTOR_SIZE];
                    uint32_t nextSector = 0;
                    
                    if (blkDev.m_Read(firstSector, buffer, 1) == 1) {
                        memcpy(&nextSector, buffer, sizeof(uint32_t));
                        
                        uint32_t currentSector = nextSector;
                        while (currentSector != 0) {
                            uint32_t tempNextSector = 0;
                            if (blkDev.m_Read(currentSector, buffer, 1) == 1) {
                                memcpy(&tempNextSector, buffer, sizeof(uint32_t));
                            }
                            
                            freeSector(currentSector);
                            
                            currentSector = tempNextSector;
                        }
                        
                        uint32_t nullSector = 0;
                        memset(buffer, 0, SECTOR_SIZE);
                        memcpy(buffer, &nullSector, sizeof(uint32_t));
                        blkDev.m_Write(firstSector, buffer, 1);
                    }
                }
                
                files[fileIndex].fileSize = 0;
            }
            
            openFiles[fd].isOpen = true;
            openFiles[fd].isRead = false;
            openFiles[fd].position = 0;
            openFiles[fd].fileIndex = fileIndex;
            openFiles[fd].lastSector = 0;
            openFiles[fd].lastSectorPos = 0;
            
            return fd;
        } else {
            if (fileIndex == (size_t)-1 || !files[fileIndex].isValidFile) {
                return -1;
            }
            
            openFiles[fd].isOpen = true;
            openFiles[fd].isRead = true;
            openFiles[fd].position = 0;
            openFiles[fd].fileIndex = fileIndex;
            openFiles[fd].lastSector = 0;
            openFiles[fd].lastSectorPos = 0;
            
            return fd;
        }
    }

    bool closeFile(int fd) {
        // Close a file descriptor.
        if (fd < 0 || fd >= OPEN_FILES_MAX || !openFiles[fd].isOpen) {
            return false;
        }
        
        openFiles[fd].isOpen = false;
        return true;
    }

    size_t readFile(int fd, void *data, size_t len) {
        // Read up to `len` bytes from the given file descriptor starting at the
        // current file position. Returns number of bytes read.
        if (fd < 0 || fd >= OPEN_FILES_MAX || !openFiles[fd].isOpen) {
            return 0;
        }
        
        uint32_t fileIndex = openFiles[fd].fileIndex;
        uint32_t position = openFiles[fd].position;
        
        if (position >= files[fileIndex].fileSize) {
            return 0;
        }
        
        if (position + len > files[fileIndex].fileSize) {
            len = files[fileIndex].fileSize - position;
        }
        
        if (len == 0) {
            return 0;
        }
        
        size_t bytesRead = 0;
        uint8_t buffer[SECTOR_SIZE];
        
        const uint32_t DATA_PER_SECTOR = SECTOR_SIZE - sizeof(uint32_t);
        uint32_t sectorIndex = position / DATA_PER_SECTOR;
        uint32_t sectorPos = sectorIndex * DATA_PER_SECTOR;
        uint32_t currentSector;
        
        if (openFiles[fd].lastSector != 0 && sectorPos >= openFiles[fd].lastSectorPos) {
            currentSector = openFiles[fd].lastSector;
            sectorIndex -= openFiles[fd].lastSectorPos / DATA_PER_SECTOR;
        } else {
            currentSector = files[fileIndex].firstSector;
            openFiles[fd].lastSectorPos = 0;
        }
        
        if (currentSector == 0) {
            return 0;
        }
        
        for (uint32_t i = 0; i < sectorIndex; i++) {
            if (blkDev.m_Read(currentSector, buffer, 1) != 1) {
                return bytesRead;
            }
            
            uint32_t nextSector;
            memcpy(&nextSector, buffer, sizeof(uint32_t));
            
            if (nextSector == 0) {
                return bytesRead;
            }
            
            currentSector = nextSector;
            openFiles[fd].lastSectorPos += DATA_PER_SECTOR;
        }
        
        openFiles[fd].lastSector = currentSector;
        
        uint32_t offsetInSector = sizeof(uint32_t) + (position - openFiles[fd].lastSectorPos);
        
        while (bytesRead < len) {
            if (blkDev.m_Read(currentSector, buffer, 1) != 1) {
                break;
            }
            
            uint32_t nextSector;
            memcpy(&nextSector, buffer, sizeof(uint32_t));
            
            uint32_t bytesToRead = SECTOR_SIZE - offsetInSector;
            if (bytesToRead > len - bytesRead) {
                bytesToRead = len - bytesRead;
            }
            
            memcpy((uint8_t*)data + bytesRead, buffer + offsetInSector, bytesToRead);
            bytesRead += bytesToRead;
            
            if (bytesRead < len) {
                if (nextSector == 0) {
                    break;
                }
                
                currentSector = nextSector;
                openFiles[fd].lastSector = currentSector;
                openFiles[fd].lastSectorPos += DATA_PER_SECTOR;
                offsetInSector = sizeof(uint32_t);
            }
        }
        
        openFiles[fd].position += bytesRead;
        
        return bytesRead;
    }

    size_t writeFile(int fd, const void *data, size_t len) {
        // Write up to `len` bytes into the file at the current file position.
        // The function manages partial-sector writes and chained sector
        // allocation as needed.
        if (fd < 0 || fd >= OPEN_FILES_MAX || !openFiles[fd].isOpen || openFiles[fd].isRead) {
            return 0;
        }
        
        if (len == 0) {
            return 0;
        }
        
        uint32_t fileIndex = openFiles[fd].fileIndex;
        uint32_t position = openFiles[fd].position;
        
        const uint32_t DATA_PER_SECTOR = SECTOR_SIZE - sizeof(uint32_t);
                
        if (files[fileIndex].firstSector == 0) {
            uint32_t newSector = allocateSector();
            if (newSector == 0) {
                return 0;
            }
            
            files[fileIndex].firstSector = newSector;
            
            uint8_t buffer[SECTOR_SIZE];
            memset(buffer, 0, SECTOR_SIZE);
            if (blkDev.m_Write(newSector, buffer, 1) != 1) {
                freeSector(newSector);
                files[fileIndex].firstSector = 0;
                return 0;
            }
            
            openFiles[fd].lastSector = newSector;
            openFiles[fd].lastSectorPos = 0;
        }
        
        uint32_t sectorIndex = position / DATA_PER_SECTOR;
        uint32_t sectorPos = sectorIndex * DATA_PER_SECTOR;
        uint32_t currentSector;
        
        if (openFiles[fd].lastSector != 0 && sectorPos >= openFiles[fd].lastSectorPos) {
            currentSector = openFiles[fd].lastSector;
            sectorIndex -= openFiles[fd].lastSectorPos / DATA_PER_SECTOR;
        } else {
            currentSector = files[fileIndex].firstSector;
            openFiles[fd].lastSectorPos = 0;
            sectorIndex = position / DATA_PER_SECTOR;
        }
        
        uint8_t buffer[SECTOR_SIZE];
        for (uint32_t i = 0; i < sectorIndex; i++) {
            if (blkDev.m_Read(currentSector, buffer, 1) != 1) {
                return 0;
            }
            
            uint32_t nextSector;
            memcpy(&nextSector, buffer, sizeof(uint32_t));
            
            if (nextSector == 0) {
                nextSector = allocateSector();
                if (nextSector == 0) {
                    return 0;
                }
                
                memcpy(buffer, &nextSector, sizeof(uint32_t));
                if (blkDev.m_Write(currentSector, buffer, 1) != 1) {
                    freeSector(nextSector);
                    return 0;
                }
                
                memset(buffer, 0, SECTOR_SIZE);
                if (blkDev.m_Write(nextSector, buffer, 1) != 1) {
                    return 0;
                }
            }
            
            currentSector = nextSector;
            openFiles[fd].lastSectorPos += DATA_PER_SECTOR;
        }
        
        openFiles[fd].lastSector = currentSector;
        
        uint32_t offsetInSector = sizeof(uint32_t) + (position - openFiles[fd].lastSectorPos);
        
        size_t bytesWritten = 0;
        const uint8_t *srcData = (const uint8_t*)data;
        
        while (bytesWritten < len) {
            if (blkDev.m_Read(currentSector, buffer, 1) != 1) {
                break;
            }
            
            uint32_t nextSector;
            memcpy(&nextSector, buffer, sizeof(uint32_t));
            
            uint32_t bytesToWrite = SECTOR_SIZE - offsetInSector;
            if (bytesToWrite > len - bytesWritten) {
                bytesToWrite = len - bytesWritten;
            }
            
            memcpy(buffer + offsetInSector, srcData + bytesWritten, bytesToWrite);
            
            if (blkDev.m_Write(currentSector, buffer, 1) != 1) {
                break;
            }
            
            bytesWritten += bytesToWrite;
            
            if (bytesWritten < len) {
                if (nextSector == 0) {
                    nextSector = allocateSector();
                    if (nextSector == 0) {
                        break;
                    }
                    
                    memcpy(buffer, &nextSector, sizeof(uint32_t));
                    if (blkDev.m_Write(currentSector, buffer, 1) != 1) {
                        freeSector(nextSector);
                        break;
                    }
                    
                    memset(buffer, 0, SECTOR_SIZE);
                    if (blkDev.m_Write(nextSector, buffer, 1) != 1) {
                        break;
                    }
                }
                
                currentSector = nextSector;
                openFiles[fd].lastSector = currentSector;
                openFiles[fd].lastSectorPos += DATA_PER_SECTOR;
                offsetInSector = sizeof(uint32_t);
            }
        }
        
        uint32_t newPosition = position + bytesWritten;
        if (newPosition > files[fileIndex].fileSize) {
            files[fileIndex].fileSize = newPosition;
        }
        
        openFiles[fd].position = newPosition;
        
        return bytesWritten;
    }

    bool deleteFile(const char *fileName) {
        // Deletes the file by name — frees all sectors belonging to the file and
        // marks the directory entry as not valid.
        size_t fileIndex = findName(fileName);
        if (fileIndex == (size_t)-1) {
            return false;
        }
        
        for (int i = 0; i < OPEN_FILES_MAX; i++) {
            if (openFiles[i].isOpen && openFiles[i].fileIndex == fileIndex) {
                openFiles[i].isOpen = false;
                openFiles[i].fileIndex = -1;
            }
        }
        
        uint32_t currentSector = files[fileIndex].firstSector;
        uint8_t buffer[SECTOR_SIZE];
        
        while (currentSector != 0) {
            uint32_t nextSector = 0;
            if (blkDev.m_Read(currentSector, buffer, 1) != 1) {
                return false;
            }
            
            memcpy(&nextSector, buffer, sizeof(uint32_t));
            
            if (!freeSector(currentSector)) {
                return false;
            }
            
            currentSector = nextSector;
        }
        
        files[fileIndex].isValidFile = false;
        files[fileIndex].firstSector = 0;
        files[fileIndex].fileSize = 0;
        memset(files[fileIndex].fileName, 0, FILENAME_LEN_MAX + 1);
        
        return true;
    }
    
    bool findFirst(TFile &file) {
        // Find the first valid file in the directory table and fill the `TFile`
        // structure with its name and size.
        index = 0;
        
        for(size_t i = 0; i < DIR_ENTRIES_MAX; i++) {
            if(files[i].isValidFile) {
                memset(file.m_FileName, 0, FILENAME_LEN_MAX + 1);
                strncpy(file.m_FileName, files[i].fileName, FILENAME_LEN_MAX);
                file.m_FileSize = files[i].fileSize;
                
                index = i + 1;
                return true;
            }
        }
        
        return false;
    }

    bool findNext(TFile &file) {        
        // Find the next valid file starting at an internal index, update `TFile`.
        for (size_t i = index; i < DIR_ENTRIES_MAX; i++) {
            if (files[i].isValidFile) {
                memset(file.m_FileName, 0, FILENAME_LEN_MAX + 1);
                strncpy(file.m_FileName, files[i].fileName, FILENAME_LEN_MAX);
                file.m_FileSize = files[i].fileSize;
                
                index = i + 1;
                return true;
            }
        }
        
        return false;
    }

private:
    bool loadFiles(void *data) {
        // Load the directory table from the disk into the provided buffer.
        // The directory table starts at sector 1 and spans `dirSectors` sectors.
        uint8_t buffer[SECTOR_SIZE];
        size_t dirSize = DIR_ENTRIES_MAX * sizeof(File);
        size_t sectorsNeeded = (dirSize + SECTOR_SIZE - 1) / SECTOR_SIZE;
        size_t remaining = dirSize;
        uint8_t *dest = (uint8_t*)data;
        
        for (uint32_t sector = 0; sector < sectorsNeeded; sector++) {
            if (blkDev.m_Read(1 + sector, buffer, 1) != 1) {
                return false;
            }
            
            size_t bytesToCopy = (remaining < SECTOR_SIZE) ? remaining : SECTOR_SIZE;
            
            memcpy(dest, buffer, bytesToCopy);
            
            dest += bytesToCopy;
            remaining -= bytesToCopy;
        }
        
        return true;
    }
    
    bool saveFiles(const void *data) {
        // Save the directory table back to the disk, writing contiguous
        // sectors starting at sector 1.
        uint8_t buffer[SECTOR_SIZE];
        size_t dirSize = DIR_ENTRIES_MAX * sizeof(File);
        size_t sectorsNeeded = (dirSize + SECTOR_SIZE - 1) / SECTOR_SIZE;
        size_t remaining = dirSize;
        const uint8_t *src = (const uint8_t*)data;
        
        for (uint32_t sector = 0; sector < sectorsNeeded; sector++) {
            memset(buffer, 0, SECTOR_SIZE);
            
            size_t bytesToCopy = (remaining < SECTOR_SIZE) ? remaining : SECTOR_SIZE;
            
            memcpy(buffer, src, bytesToCopy);
            
            if (blkDev.m_Write(1 + sector, buffer, 1) != 1) {
                return false;
            }
            
            src += bytesToCopy;
            remaining -= bytesToCopy;
        }
        
        return true;
    }
    
    size_t findName(const char *fileName) {
        // Find a file by name in the in-memory directory table. Returns the
        // index in the files[] array or (size_t)-1 if not found.
        if (fileName == nullptr) {
            return -1;
        }
        
        for (uint32_t i = 0; i < DIR_ENTRIES_MAX; i++) {
            if (files[i].isValidFile && 
                files[i].fileName[0] != '\0' && 
                strncmp(fileName, files[i].fileName, FILENAME_LEN_MAX) == 0) {
                return i;
            }
        }
        return -1;
    }

    uint32_t allocateSector() {
        if (firstFreeSector == 0) {
            return 0; // No free sectors
        }
        
        uint8_t buffer[SECTOR_SIZE];
        if (blkDev.m_Read(firstFreeSector, buffer, 1) != 1) {
            return 0;
        }
        
        uint32_t nextSector;
        memcpy(&nextSector, buffer, sizeof(uint32_t));
        
        // Allocate the first sector from the free list. The free list is
        // organized as a singly-linked chain of sectors where the first 4
        // bytes of each sector point to the next free sector (0 = end).
        uint32_t allocatedSector = firstFreeSector;
        firstFreeSector = nextSector;
        
        return allocatedSector;
    }

    bool freeSector(uint32_t sector) {
        uint8_t buffer[SECTOR_SIZE];
        memset(buffer, 0, SECTOR_SIZE);
        memcpy(buffer, &firstFreeSector, sizeof(uint32_t));
        
        if (blkDev.m_Write(sector, buffer, 1) != 1) {
            return false;
        }
        
        // Push the freed sector onto the free list head.
        firstFreeSector = sector;
        
        return true;
    }

    TBlkDev blkDev;

    uint32_t dataStartSector;
    uint32_t firstFreeSector;

    File files[DIR_ENTRIES_MAX];
    OpenFile openFiles[OPEN_FILES_MAX];
    size_t index = 0;
};

#include "simple_test.inc"