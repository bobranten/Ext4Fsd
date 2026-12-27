/*
 * volume.c: formatting of a Windows volume as ext2, ext3 or ext4.
 */

#include <windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <string.h>
#include "volume.h"

#ifndef FILE_OPEN
#define FILE_OPEN                       0x00000001
#endif
#ifndef FILE_NO_INTERMEDIATE_BUFFERING
#define FILE_NO_INTERMEDIATE_BUFFERING  0x00000008
#endif
#ifndef FILE_SYNCHRONOUS_IO_NONALERT
#define FILE_SYNCHRONOUS_IO_NONALERT    0x00000020
#endif

/* SystemFunction036 in advapi32, there since Windows XP */
BOOLEAN NTAPI SystemFunction036(PVOID Buffer, ULONG Length);
#define RtlGenRandom SystemFunction036

#define BUFFER_SIZE     (1024 * 1024)
#define LOCK_RETRIES    10

typedef struct _FORMAT_CONTEXT {
    const EXT_FORMAT   *Format;
    HANDLE              Handle;
    PUCHAR              Buffer;     /* page aligned */
} FORMAT_CONTEXT;

static DWORD OpenVolume(PCWSTR Name, PHANDLE Handle)
{
    UNICODE_STRING      Path;
    OBJECT_ATTRIBUTES   Attributes;
    IO_STATUS_BLOCK     Iosb;
    NTSTATUS            Status;

    if (wcslen(Name) > 0x7FFF / sizeof(WCHAR)) {
        return ERROR_INVALID_PARAMETER;
    }

    Path.Buffer = (PWSTR)Name;
    Path.Length = (USHORT)(wcslen(Name) * sizeof(WCHAR));
    Path.MaximumLength = Path.Length;
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE,
                               NULL, NULL);

    Status = NtCreateFile(Handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                          &Attributes, &Iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT |
                          FILE_NO_INTERMEDIATE_BUFFERING, NULL, 0);

    return NT_SUCCESS(Status) ? ERROR_SUCCESS : RtlNtStatusToDosError(Status);
}

static DWORD Control(HANDLE Handle, DWORD Code, PVOID Out, DWORD Size)
{
    DWORD Bytes;

    if (DeviceIoControl(Handle, Code, NULL, 0, Out, Size, &Bytes, NULL)) {
        return ERROR_SUCCESS;
    }
    return GetLastError();
}

static DWORD LockVolume(HANDLE Handle)
{
    DWORD rc = ERROR_SUCCESS;
    int i;

    /* somebody like an antivirus might have a file open for a moment */
    for (i = 0; i < LOCK_RETRIES; i++) {
        rc = Control(Handle, FSCTL_LOCK_VOLUME, NULL, 0);
        if (rc == ERROR_SUCCESS) {
            break;
        }
        Sleep(200);
    }

    return rc;
}

/*
 * Returns a handle to a volume that is locked and has no filesystem mounted.
 */
static DWORD AcquireVolume(const EXT_FORMAT *Format, PHANDLE Handle)
{
    DWORD rc;

    rc = OpenVolume(Format->Volume, Handle);
    if (rc) {
        return rc;
    }

    rc = LockVolume(*Handle);
    if (rc && Format->Force) {
        /* invalidate the open files, and lock what is mounted after that */
        rc = Control(*Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0);
        CloseHandle(*Handle);
        if (rc == ERROR_SUCCESS) {
            rc = OpenVolume(Format->Volume, Handle);
        }
        if (rc) {
            return rc;
        }
        rc = LockVolume(*Handle);
    }

    /*
     * The old filesystem has to go before anything is written, otherwise it
     * could write its cached metadata on top of the new filesystem.
     */
    if (rc == ERROR_SUCCESS) {
        rc = Control(*Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0);
    }
    if (rc) {
        CloseHandle(*Handle);
    }

    return rc;
}

/*
 * Something could have tried to mount the volume while it was formatted, and
 * the system then remembers it as unrecognized. Dismount it once more to have
 * the new filesystem recognized the next time the volume is accessed.
 */
static void RemountVolume(PCWSTR Name)
{
    HANDLE Handle;

    if (OpenVolume(Name, &Handle) == ERROR_SUCCESS) {
        if (LockVolume(Handle) == ERROR_SUCCESS) {
            Control(Handle, FSCTL_DISMOUNT_VOLUME, NULL, 0);
        }
        CloseHandle(Handle);
    }
}

static int VolumeWrite(void *Context, uint64_t Offset, const void *Buffer,
                       uint32_t Length)
{
    FORMAT_CONTEXT *Fc = (FORMAT_CONTEXT *)Context;
    const UCHAR *p = (const UCHAR *)Buffer;
    LARGE_INTEGER Position;
    DWORD Bytes, Size;

    Position.QuadPart = (LONGLONG)Offset;
    if (!SetFilePointerEx(Fc->Handle, Position, NULL, FILE_BEGIN)) {
        return (int)GetLastError();
    }

    while (Length) {
        Size = Length < BUFFER_SIZE ? Length : BUFFER_SIZE;
        memcpy(Fc->Buffer, p, Size);
        if (!WriteFile(Fc->Handle, Fc->Buffer, Size, &Bytes, NULL)) {
            return (int)GetLastError();
        }
        if (Bytes != Size) {
            return ERROR_WRITE_FAULT;
        }
        p += Size;
        Length -= Size;
    }

    return 0;
}

/*
 * Lock the volume again with a new handle. The old filesystem has been wiped
 * by then, so this one belongs to the raw filesystem of Windows.
 */
static DWORD ReopenVolume(FORMAT_CONTEXT *Fc)
{
    DWORD rc;

    CloseHandle(Fc->Handle);
    rc = OpenVolume(Fc->Format->Volume, &Fc->Handle);
    if (rc) {
        Fc->Handle = NULL;
        return rc;
    }

    /* "access denied" would mean that nothing has been written yet */
    rc = LockVolume(Fc->Handle);
    if (rc) {
        return rc == ERROR_ACCESS_DENIED ? ERROR_BUSY : rc;
    }

    Control(Fc->Handle, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0);
    return ERROR_SUCCESS;
}

static int VolumeFlush(void *Context)
{
    FORMAT_CONTEXT *Fc = (FORMAT_CONTEXT *)Context;
    DWORD rc;

    if (FlushFileBuffers(Fc->Handle)) {
        return 0;
    }
    rc = GetLastError();

    /* the FAT and exFAT drivers can't flush a volume that is dismounted */
    if (rc == ERROR_NOT_READY) {
        rc = ReopenVolume(Fc);
        if (rc) {
            return (int)rc;
        }
        if (FlushFileBuffers(Fc->Handle)) {
            return 0;
        }
        rc = GetLastError();
    }

    /* not all devices have a cache to flush */
    if (rc == ERROR_INVALID_FUNCTION || rc == ERROR_NOT_SUPPORTED) {
        return 0;
    }
    return (int)rc;
}

static int VolumeProgress(void *Context, unsigned Percent)
{
    FORMAT_CONTEXT *Fc = (FORMAT_CONTEXT *)Context;

    if (Fc->Format->Progress == NULL) {
        return 0;
    }
    return Fc->Format->Progress(Fc->Format->Context, Percent) ?
           0 : ERROR_CANCELLED;
}

static DWORD ConvertError(int rc)
{
    switch (rc) {
    case MKEXT_ERR_PARAM:
        return ERROR_INVALID_PARAMETER;
    case MKEXT_ERR_SMALL:
        return ERROR_DISK_FULL;
    case MKEXT_ERR_LARGE:
        return ERROR_NOT_SUPPORTED;
    case MKEXT_ERR_MEMORY:
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    return (DWORD)rc;
}

DWORD ExtFormatVolume(const EXT_FORMAT *Format)
{
    FORMAT_CONTEXT          Fc;
    MKEXT_PARAMS            Params;
    GET_LENGTH_INFORMATION  Length;
    DISK_GEOMETRY           Geometry;
    FILETIME                Time;
    ULARGE_INTEGER          Now;
    DWORD                   rc;

    memset(&Fc, 0, sizeof(Fc));
    memset(&Params, 0, sizeof(Params));
    Fc.Format = Format;

    if (Format->Label && Format->Label[0]) {
        /* the size of the buffer without the terminator is the limit */
        if (!WideCharToMultiByte(CP_UTF8, 0, Format->Label, -1, Params.Label,
                                 sizeof(Params.Label), NULL, NULL)) {
            return ERROR_LABEL_TOO_LONG;
        }
    }

    if (!RtlGenRandom(Params.Uuid, sizeof(Params.Uuid)) ||
        !RtlGenRandom(Params.HashSeed, sizeof(Params.HashSeed))) {
        return ERROR_GEN_FAILURE;
    }
    /* mark it as a random uuid */
    Params.Uuid[6] = (Params.Uuid[6] & 0x0F) | 0x40;
    Params.Uuid[8] = (Params.Uuid[8] & 0x3F) | 0x80;

    /* 100 ns units since 1601 */
    GetSystemTimeAsFileTime(&Time);
    Now.LowPart = Time.dwLowDateTime;
    Now.HighPart = Time.dwHighDateTime;
    Params.Now = Now.QuadPart / 10000000 - 11644473600ULL;

    Fc.Buffer = (PUCHAR)VirtualAlloc(NULL, BUFFER_SIZE, MEM_COMMIT,
                                     PAGE_READWRITE);
    if (Fc.Buffer == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    rc = AcquireVolume(Format, &Fc.Handle);
    if (rc) {
        VirtualFree(Fc.Buffer, 0, MEM_RELEASE);
        return rc;
    }

    rc = Control(Fc.Handle, IOCTL_DISK_IS_WRITABLE, NULL, 0);
    if (rc != ERROR_WRITE_PROTECT) {
        /* spanned volumes only support the old geometry request */
        rc = Control(Fc.Handle, IOCTL_DISK_GET_DRIVE_GEOMETRY,
                     &Geometry, sizeof(Geometry));
    }
    if (rc == ERROR_SUCCESS) {
        rc = Control(Fc.Handle, IOCTL_DISK_GET_LENGTH_INFO,
                     &Length, sizeof(Length));
    }

    if (rc == ERROR_SUCCESS) {

        /* filesystems hide the sectors after their own end, ignore errors */
        Control(Fc.Handle, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0);

        Params.Version = Format->Version;
        Params.VolumeSize = (uint64_t)Length.Length.QuadPart;
        Params.SectorSize = Geometry.BytesPerSector;
        Params.BlockSize = Format->BlockSize;
        Params.ZeroAll = !Format->Quick;
        Params.Write = VolumeWrite;
        Params.Flush = VolumeFlush;
        Params.Progress = VolumeProgress;
        Params.Context = &Fc;

        rc = ConvertError(MkExtFormat(&Params));
    }

    if (Fc.Handle) {
        Control(Fc.Handle, FSCTL_UNLOCK_VOLUME, NULL, 0);
        CloseHandle(Fc.Handle);
    }
    VirtualFree(Fc.Buffer, 0, MEM_RELEASE);

    RemountVolume(Format->Volume);

    if (rc == ERROR_SUCCESS && Format->Progress) {
        Format->Progress(Format->Context, 100);
    }

    return rc;
}
