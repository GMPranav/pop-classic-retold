#include "io.h"
#include "sync.h"
#include "memory.h"
#include <cstring>
#include <algorithm>
#include <cctype>

std::filesystem::path ResolveGuestPath(const std::string& guestPath)
{
    std::string p = guestPath;
    for (char& c : p) {
        if (c == '\\') c = '/';
    }

    // Strip device prefixes
    const char* prefixes[] = {
        "game:/", "game:",
        "d:/", "d:",
        "/device/cdrom0/", "/device/cdrom0",
        "\\device\\cdrom0\\", "\\device\\cdrom0",
        "/device/harddisk0/partition1/", "/device/harddisk0/partition1",
        "save:/", "save:",
        nullptr
    };

    std::string lowerP = p;
    std::transform(lowerP.begin(), lowerP.end(), lowerP.begin(), [](unsigned char c){ return std::tolower(c); });

    for (int i = 0; prefixes[i] != nullptr; i++) {
        std::string pref = prefixes[i];
        if (lowerP.rfind(pref, 0) == 0) {
            p = p.substr(pref.length());
            while (!p.empty() && (p[0] == '/' || p[0] == '\\')) {
                p.erase(0, 1);
            }
            break;
        }
    }

    if (p.empty()) {
        return ".";
    }

    // Check direct existence
    if (std::filesystem::exists(p)) {
        return std::filesystem::path(p);
    }

    // Case-insensitive lookup in current directory
    std::string targetFilename = std::filesystem::path(p).filename().string();
    std::string lowerTarget = targetFilename;
    std::transform(lowerTarget.begin(), lowerTarget.end(), lowerTarget.begin(), [](unsigned char c){ return std::tolower(c); });

    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(".", ec)) {
        std::string entryName = entry.path().filename().string();
        std::string lowerEntry = entryName;
        std::transform(lowerEntry.begin(), lowerEntry.end(), lowerEntry.begin(), [](unsigned char c){ return std::tolower(c); });
        if (lowerEntry == lowerTarget) {
            return entry.path();
        }
    }

    return std::filesystem::path(p);
}

static std::string ExtractPathFromAttributes(XOBJECT_ATTRIBUTES* attributes)
{
    if (!attributes || !attributes->Name)
        return "";

    auto* ansiStr = attributes->Name.get();
    if (!ansiStr || !ansiStr->Buffer)
        return "";

    const char* buf = ansiStr->Buffer.get();
    if (!buf)
        return "";

    uint16_t len = ansiStr->Length;
    return std::string(buf, len);
}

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
)
{
    (void)allocationSize; (void)fileAttributes; (void)shareAccess; (void)createOptions;
    std::string guestPath = ExtractPathFromAttributes(attributes);
    std::filesystem::path hostPath = ResolveGuestPath(guestPath);

    const char* mode = "rb";
    if (desiredAccess & 0x40000000) // GENERIC_WRITE
    {
        if (createDisposition == 2) // CREATE_ALWAYS
            mode = "wb+";
        else
            mode = "rb+";
    }

    FILE* fp = fopen(hostPath.string().c_str(), mode);
    if (!fp && (desiredAccess & 0x40000000)) {
        fp = fopen(hostPath.string().c_str(), "wb+");
    }

    if (!fp) {
        printf("[-] [io] NtCreateFile failed: guest '%s' -> host '%s'\n", guestPath.c_str(), hostPath.string().c_str());
        fflush(stdout);
        if (ioStatusBlock) {
            ioStatusBlock->Status = 0xC000000F; // STATUS_NO_SUCH_FILE
            ioStatusBlock->Information = 0;
        }
        return 0xC000000F;
    }

    fseek(fp, 0, SEEK_END);
    uint64_t sz = _ftelli64(fp);
    fseek(fp, 0, SEEK_SET);

    bool isReadOnly = (desiredAccess & (0x40000000 | 0x00000002 | 0x00000004)) == 0;
    FileHandle* fh = CreateKernelObject<FileHandle>(fp, hostPath.string(), sz, isReadOnly);
    uint32_t handle = GetKernelHandle(fh);
    if (fileHandle) *fileHandle = handle;

    printf("[+] [io] NtCreateFile: '%s' -> '%s' (handle 0x%08X, size %llu bytes, %s)\n",
           guestPath.c_str(), hostPath.string().c_str(), handle, (unsigned long long)sz,
           isReadOnly ? "RAM cached" : "file stream");
    fflush(stdout);

    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = 1; // FILE_OPENED
    }

    return STATUS_SUCCESS;
}

uint32_t NtOpenFile(
    be<uint32_t>* fileHandle,
    uint32_t desiredAccess,
    XOBJECT_ATTRIBUTES* attributes,
    XIO_STATUS_BLOCK* ioStatusBlock,
    uint32_t openOptions
)
{
    return NtCreateFile(fileHandle, desiredAccess, attributes, ioStatusBlock, nullptr, 0, 0, 1 /* OPEN_EXISTING */, openOptions);
}

uint32_t NtReadFile(
    uint32_t fileHandle,
    uint32_t eventHandle,
    uint32_t apcRoutine,
    uint32_t apcContext,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* buffer,
    uint32_t length,
    be<int64_t>* byteOffset
)
{
    (void)apcRoutine; (void)apcContext;
    FileHandle* fh = GetKernelObject<FileHandle>(fileHandle);
    if (!fh || (!fh->fp && !fh->isMemoryCached)) {
        if (ioStatusBlock) ioStatusBlock->Status = 0xC0000008; // STATUS_INVALID_HANDLE
        return 0xC0000008;
    }

    std::lock_guard<std::mutex> ioLock(fh->ioMutex);
    if (byteOffset && *byteOffset >= 0) {
        fh->currentOffset = (uint64_t)*byteOffset;
        if (fh->fp) {
            _fseeki64(fh->fp, *byteOffset, SEEK_SET);
        }
    }

    size_t readBytes = 0;
    if (fh->isMemoryCached) {
        if (fh->currentOffset >= fh->fileSize) {
            printf("[io] NtReadFile EOF: handle=0x%08X len=%u off=%llu size=%llu\n", fileHandle, length,
                   (unsigned long long)fh->currentOffset, (unsigned long long)fh->fileSize);
            readBytes = 0;
            if (ioStatusBlock) {
                ioStatusBlock->Status = 0xC0000011; // STATUS_END_OF_FILE
                ioStatusBlock->Information = 0;
            }
            if (eventHandle) {
                Event* ev = GetKernelObject<Event>(eventHandle);
                if (ev) ev->Set();
            }
            return 0xC0000011;
        }
        readBytes = std::min((uint64_t)length, fh->fileSize - fh->currentOffset);
        if (readBytes > 0 && buffer) {
            std::memcpy(buffer, fh->data.data() + fh->currentOffset, readBytes);
            fh->currentOffset += readBytes;
        }
    } else if (fh->fp) {
        if (fh->fileSize > 0 && fh->currentOffset >= fh->fileSize) {
            readBytes = 0;
            if (ioStatusBlock) {
                ioStatusBlock->Status = 0xC0000011; // STATUS_END_OF_FILE
                ioStatusBlock->Information = 0;
            }
            if (eventHandle) {
                Event* ev = GetKernelObject<Event>(eventHandle);
                if (ev) ev->Set();
            }
            return 0xC0000011;
        }
        readBytes = fread(buffer, 1, length, fh->fp);
        fh->currentOffset += readBytes;
        if (readBytes == 0 && length > 0 && feof(fh->fp)) {
            if (ioStatusBlock) {
                ioStatusBlock->Status = 0xC0000011; // STATUS_END_OF_FILE
                ioStatusBlock->Information = 0;
            }
            if (eventHandle) {
                Event* ev = GetKernelObject<Event>(eventHandle);
                if (ev) ev->Set();
            }
            return 0xC0000011;
        }
    }

    static int s_reads = 0;
    if (getenv("POP_IO_LOG")) { printf("[rd] h=%08X off=%lld len=%u got=%zu\n", fileHandle, (long long)fh->currentOffset - (long long)readBytes, length, readBytes); }
    if (++s_reads <= 20 || (s_reads % 5000) == 0) {
        printf("[io] NtReadFile: handle=0x%08X len=%u curOff=%lld -> read %zu (total %d reads)\n",
               fileHandle, length, (long long)fh->currentOffset, readBytes, s_reads);
        fflush(stdout);
    }

    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = (uint32_t)readBytes;
    }

    if (eventHandle) {
        Event* ev = GetKernelObject<Event>(eventHandle);
        if (ev) ev->Set();
    }

    return STATUS_SUCCESS;
}

uint32_t NtWriteFile(
    uint32_t fileHandle,
    uint32_t eventHandle,
    uint32_t apcRoutine,
    uint32_t apcContext,
    XIO_STATUS_BLOCK* ioStatusBlock,
    const void* buffer,
    uint32_t length,
    be<int64_t>* byteOffset
)
{
    (void)apcRoutine; (void)apcContext;
    FileHandle* fh = GetKernelObject<FileHandle>(fileHandle);
    if (!fh || !fh->fp) {
        if (ioStatusBlock) ioStatusBlock->Status = 0xC0000008;
        return 0xC0000008;
    }

    if (byteOffset && *byteOffset >= 0) {
        _fseeki64(fh->fp, *byteOffset, SEEK_SET);
        fh->currentOffset = *byteOffset;
    }

    size_t written = fwrite(buffer, 1, length, fh->fp);
    fh->currentOffset += written;
    if (fh->currentOffset > fh->fileSize) fh->fileSize = fh->currentOffset;

    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = (uint32_t)written;
    }

    if (eventHandle) {
        Event* ev = GetKernelObject<Event>(eventHandle);
        if (ev) ev->Set();
    }

    return STATUS_SUCCESS;
}

uint32_t NtSetInformationFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* fileInformation,
    uint32_t length,
    uint32_t fileInformationClass
)
{
    (void)length;
    FileHandle* fh = GetKernelObject<FileHandle>(fileHandle);
    if (!fh || (!fh->fp && !fh->isMemoryCached)) {
        if (ioStatusBlock) ioStatusBlock->Status = 0xC0000008;
        return 0xC0000008;
    }

    // Class 14: FilePositionInformation
    if (fileInformationClass == 14)
    {
        auto* posInfo = reinterpret_cast<FILE_POSITION_INFORMATION*>(fileInformation);
        int64_t off = posInfo->CurrentByteOffset;
        fh->currentOffset = (uint64_t)off;
        if (fh->fp) {
            _fseeki64(fh->fp, off, SEEK_SET);
        }

        if (ioStatusBlock) {
            ioStatusBlock->Status = STATUS_SUCCESS;
            ioStatusBlock->Information = 0;
        }
        return STATUS_SUCCESS;
    }

    // Class 20 or 41: FileEndOfFileInformation
    if (fileInformationClass == 20 || fileInformationClass == 41)
    {
        auto* eof = reinterpret_cast<be<int64_t>*>(fileInformation);
        fh->fileSize = (uint64_t)*eof;
        if (ioStatusBlock) {
            ioStatusBlock->Status = STATUS_SUCCESS;
            ioStatusBlock->Information = 0;
        }
        return STATUS_SUCCESS;
    }

    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = 0;
    }
    return STATUS_SUCCESS;
}

uint32_t NtQueryInformationFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* fileInformation,
    uint32_t length,
    uint32_t fileInformationClass
)
{
    FileHandle* fh = GetKernelObject<FileHandle>(fileHandle);
    if (!fh) {
        if (ioStatusBlock) ioStatusBlock->Status = 0xC0000008;
        return 0xC0000008;
    }

    if (fileInformation && length > 0) {
        std::memset(fileInformation, 0, length);
    }

    // Class 5: FileStandardInformation
    if (fileInformationClass == 5)
    {
        auto* stdInfo = reinterpret_cast<FILE_STANDARD_INFORMATION*>(fileInformation);
        stdInfo->AllocationSize = fh->fileSize;
        stdInfo->EndOfFile = fh->fileSize;
        stdInfo->NumberOfLinks = 1;
        stdInfo->DeletePending = 0;
        stdInfo->Directory = 0;
        stdInfo->Reserved = 0;

        if (ioStatusBlock) {
            ioStatusBlock->Status = STATUS_SUCCESS;
            ioStatusBlock->Information = sizeof(FILE_STANDARD_INFORMATION);
        }
        return STATUS_SUCCESS;
    }

    // Class 14: FilePositionInformation
    if (fileInformationClass == 14)
    {
        auto* posInfo = reinterpret_cast<FILE_POSITION_INFORMATION*>(fileInformation);
        posInfo->CurrentByteOffset = (int64_t)fh->currentOffset;

        if (ioStatusBlock) {
            ioStatusBlock->Status = STATUS_SUCCESS;
            ioStatusBlock->Information = sizeof(FILE_POSITION_INFORMATION);
        }
        return STATUS_SUCCESS;
    }

    // Class 34: FileNetworkOpenInformation
    if (fileInformationClass == 34)
    {
        auto* netInfo = reinterpret_cast<FILE_NETWORK_OPEN_INFORMATION*>(fileInformation);
        netInfo->AllocationSize = fh->fileSize;
        netInfo->EndOfFile = fh->fileSize;
        netInfo->FileAttributes = 0x80; // FILE_ATTRIBUTE_NORMAL

        if (ioStatusBlock) {
            ioStatusBlock->Status = STATUS_SUCCESS;
            ioStatusBlock->Information = sizeof(FILE_NETWORK_OPEN_INFORMATION);
        }
        return STATUS_SUCCESS;
    }

    // Class 37: FileAlignmentInformation
    if (fileInformationClass == 37)
    {
        if (fileInformation && length >= 4) {
            *reinterpret_cast<uint32_t*>(fileInformation) = 0;
        }
        if (ioStatusBlock) {
            ioStatusBlock->Status = STATUS_SUCCESS;
            ioStatusBlock->Information = 4;
        }
        return STATUS_SUCCESS;
    }

    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = 0;
    }
    return STATUS_SUCCESS;
}

uint32_t NtQueryFullAttributesFile(
    XOBJECT_ATTRIBUTES* attributes,
    FILE_NETWORK_OPEN_INFORMATION* fileInformation
)
{
    std::string guestPath = ExtractPathFromAttributes(attributes);
    std::filesystem::path hostPath = ResolveGuestPath(guestPath);

    if (!std::filesystem::exists(hostPath)) {
        return 0xC000000F; // STATUS_NO_SUCH_FILE
    }

    uint64_t sz = std::filesystem::file_size(hostPath);
    *fileInformation = {};
    fileInformation->AllocationSize = sz;
    fileInformation->EndOfFile = sz;
    fileInformation->FileAttributes = 0x80; // FILE_ATTRIBUTE_NORMAL

    return STATUS_SUCCESS;
}

uint32_t NtQueryVolumeInformationFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock,
    void* fsInformation,
    uint32_t length,
    uint32_t fsInformationClass
)
{
    (void)fileHandle; (void)fsInformation; (void)length; (void)fsInformationClass;
    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = 0;
    }
    return STATUS_SUCCESS;
}

uint32_t NtFlushBuffersFile(
    uint32_t fileHandle,
    XIO_STATUS_BLOCK* ioStatusBlock
)
{
    FileHandle* fh = GetKernelObject<FileHandle>(fileHandle);
    if (fh && fh->fp) {
        fflush(fh->fp);
    }
    if (ioStatusBlock) {
        ioStatusBlock->Status = STATUS_SUCCESS;
        ioStatusBlock->Information = 0;
    }
    return STATUS_SUCCESS;
}

uint32_t NtClose(uint32_t handle)
{
    if (handle == GUEST_INVALID_HANDLE_VALUE || handle == 0)
        return 0xFFFFFFFF;

    if (IsKernelObject(handle))
    {
        DestroyKernelObject(handle);
        return STATUS_SUCCESS;
    }

    return STATUS_SUCCESS;
}

void RtlInitAnsiString(XANSI_STRING* destination, char* source)
{
    if (!destination) return;
    const uint16_t len = source ? (uint16_t)strlen(source) : 0;
    destination->Length = len;
    destination->MaximumLength = len + 1;
    destination->Buffer = source;
}

void RtlFreeAnsiString(XANSI_STRING* string)
{
    (void)string;
}

void RtlInitUnicodeString(XUNICODE_STRING* destination, wchar_t* source)
{
    if (!destination) return;
    const uint16_t len = source ? (uint16_t)(wcslen(source) * sizeof(wchar_t)) : 0;
    destination->Length = len;
    destination->MaximumLength = len + sizeof(wchar_t);
    destination->Buffer = g_memory.MapVirtual(source);
}

uint32_t RtlUnicodeStringToAnsiString(XANSI_STRING* destination, const XUNICODE_STRING* source, bool allocate)
{
    (void)allocate;
    if (!destination || !source || !source->Buffer) return STATUS_FAIL_CHECK;
    const wchar_t* srcBuf = (const wchar_t*)g_memory.Translate(source->Buffer);
    uint32_t count = source->Length / sizeof(wchar_t);

    char* dstBuf = destination->Buffer;
    for (uint32_t i = 0; i < count; i++) {
        dstBuf[i] = (char)srcBuf[i];
    }
    dstBuf[count] = '\0';
    destination->Length = (uint16_t)count;
    destination->MaximumLength = (uint16_t)(count + 1);

    return STATUS_SUCCESS;
}
