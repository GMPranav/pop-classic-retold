#pragma once

#include "xdm.h"
#include <xbox.h>
#include <cstdio>
#include <string>
#include <vector>
#include <mutex>
#include <algorithm>
#include <filesystem>

struct XUNICODE_STRING
{
    be<uint16_t> Length;
    be<uint16_t> MaximumLength;
    be<uint32_t> Buffer;
};

struct FILE_POSITION_INFORMATION
{
    be<int64_t> CurrentByteOffset;
};

struct FILE_STANDARD_INFORMATION
{
    be<int64_t> AllocationSize;
    be<int64_t> EndOfFile;
    be<uint32_t> NumberOfLinks;
    uint8_t DeletePending;
    uint8_t Directory;
    uint16_t Reserved;
};

struct FILE_NETWORK_OPEN_INFORMATION
{
    be<int64_t> CreationTime;
    be<int64_t> LastAccessTime;
    be<int64_t> LastWriteTime;
    be<int64_t> ChangeTime;
    be<int64_t> AllocationSize;
    be<int64_t> EndOfFile;
    be<uint32_t> FileAttributes;
    be<uint32_t> Reserved;
};

struct FileHandle final : KernelObject
{
    FILE* fp = nullptr;
    std::string path;
    uint64_t fileSize = 0;
    uint64_t currentOffset = 0;
    bool isMemoryCached = false;
    std::vector<uint8_t> data;
    std::mutex ioMutex; // loader threads share handles: offset + read must be one atomic step

    FileHandle(FILE* f, const std::string& p, uint64_t size, bool readOnly = false)
        : fp(f), path(p), fileSize(size), currentOffset(0), isMemoryCached(readOnly)
    {
        if (readOnly && f) {
            if (size > 0) {
                data.resize(size);
                fseek(f, 0, SEEK_SET);
                size_t readCount = fread(data.data(), 1, size, f);
                data.resize(readCount);
                fileSize = readCount;
            }
            fclose(f);
            fp = nullptr;
        }
    }

    ~FileHandle() override
    {
        if (fp) {
            fclose(fp);
            fp = nullptr;
        }
    }

    uint32_t Wait(uint32_t timeout) override
    {
        (void)timeout;
        return STATUS_SUCCESS;
    }
};

std::filesystem::path ResolveGuestPath(const std::string& guestPath);

uint32_t NtCreateFile(
    be<uint32_t>* fileHandle,
    uint32_t desiredAccess,
    XOBJECT_ATTRIBUTES* attributes,
    XIO_STATUS_BLOCK* ioStatusBlock,
    be<int64_t>* allocationSize,
    uint32_t fileAttributes,
    uint32_t shareAccess,
    uint32_t createDisposition,
    uint32_t createOptions
);

uint32_t NtOpenFile(
    be<uint32_t>* fileHandle,
    uint32_t desiredAccess,
    XOBJECT_ATTRIBUTES* attributes,
    XIO_STATUS_BLOCK* ioStatusBlock,
    uint32_t openOptions
);

uint32_t NtReadFile(
    uint32_t fileHandle,
    uint32_t eventHandle,
    uint32_t apcRoutine,
    uint32_t apcContext,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* buffer,
    uint32_t length,
    be<int64_t>* byteOffset
);

uint32_t NtWriteFile(
    uint32_t fileHandle,
    uint32_t eventHandle,
    uint32_t apcRoutine,
    uint32_t apcContext,
    XIO_STATUS_BLOCK* ioStatusBlock,
    const void* buffer,
    uint32_t length,
    be<int64_t>* byteOffset
);

uint32_t NtSetInformationFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* fileInformation,
    uint32_t length,
    uint32_t fileInformationClass
);

uint32_t NtQueryInformationFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* fileInformation,
    uint32_t length,
    uint32_t fileInformationClass
);

uint32_t NtQueryFullAttributesFile(
    XOBJECT_ATTRIBUTES* attributes,
    FILE_NETWORK_OPEN_INFORMATION* fileInformation
);

uint32_t NtQueryVolumeInformationFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* fsInformation,
    uint32_t length,
    uint32_t fsInformationClass
);

uint32_t NtFlushBuffersFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock
);

uint32_t NtClose(uint32_t handle);

void RtlInitAnsiString(XANSI_STRING* destination, char* source);
void RtlFreeAnsiString(XANSI_STRING* string);
void RtlInitUnicodeString(XUNICODE_STRING* destination, wchar_t* source);
uint32_t RtlUnicodeStringToAnsiString(XANSI_STRING* destination, const XUNICODE_STRING* source, bool allocate);
