/*
 * uext.c: lets format.com create ext2, ext3 and ext4 filesystems, and lets
 * chkdsk.exe check and repair them.
 *
 * For "format X: /fs:NAME" Windows loads UNAME.DLL from the system directory
 * and calls its FormatEx function. The same binary is installed as uext2.dll,
 * uext3.dll and uext4.dll, the file name selects the type of filesystem.
 *
 * chkdsk finds the DLL in the same way and calls ChkdskEx. It doesn't ask the
 * driver for the name of the filesystem, it only knows those from Microsoft
 * and uses RAW for all others, so this is also installed as uraw.dll. The work
 * is done by e2fsck.exe from e2fsprogs, see Ext2Fsck, that is installed in the
 * system directory too.
 *
 * The interface is not documented by Microsoft. What is used here for FormatEx
 * is the same as in ubtrfs.dll of WinBtrfs,
 * https://github.com/maharmstone/btrfs. The arguments of ChkdskEx are what
 * chkdsk.exe of Windows Server 2022 was seen to use with a FAT32 volume.
 *
 * The list in the format dialog of the Explorer is fixed, it is not possible
 * to add a filesystem there.
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "volume.h"

/* C++ objects from ulib.dll, only the pointer to the text is used */
typedef struct _DSTRING {
    PVOID       Table;
    PVOID       Reserved;
    PWSTR       String;
} DSTRING, *PDSTRING;

typedef struct _FORMAT_OPTIONS {
    USHORT      Reserved1;
    USHORT      Reserved2;
    ULONG       Flags;
    PDSTRING    Label;
} FORMAT_OPTIONS, *PFORMAT_OPTIONS;

#define FORMAT_FLAG_QUICK           0x00000001
#define FORMAT_FLAG_DISMOUNT_FIRST  0x00000004

static HMODULE Module;

/* 2, 3 or 4 from the name of this file, 0 if it is something else */
static int GetVersionFromName(void)
{
    WCHAR Path[MAX_PATH], *Name;
    DWORD Length;

    Length = GetModuleFileNameW(Module, Path, MAX_PATH);
    if (Length == 0 || Length >= MAX_PATH) {
        return 0;
    }

    Name = wcsrchr(Path, L'\\');
    Name = Name ? Name + 1 : Path;

    if (lstrcmpiW(Name, L"uext2.dll") == 0) {
        return 2;
    }
    if (lstrcmpiW(Name, L"uext3.dll") == 0) {
        return 3;
    }
    if (lstrcmpiW(Name, L"uext4.dll") == 0) {
        return 4;
    }
    return 0;
}

BOOL WINAPI FormatEx(PDSTRING Volume, PVOID Message, PFORMAT_OPTIONS Options,
                     ULONG MediaType)
{
    EXT_FORMAT Format;
    DWORD rc;

    UNREFERENCED_PARAMETER(Message);
    UNREFERENCED_PARAMETER(MediaType);

    if (Volume == NULL || Volume->String == NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    memset(&Format, 0, sizeof(Format));
    Format.Volume = Volume->String;
    Format.Version = GetVersionFromName();
    if (Options) {
        Format.Quick = (Options->Flags & FORMAT_FLAG_QUICK) != 0;
        Format.Force = (Options->Flags & FORMAT_FLAG_DISMOUNT_FIRST) != 0;
        if (Options->Label) {
            Format.Label = Options->Label->String;
        }
    }

    rc = ExtFormatVolume(&Format);
    SetLastError(rc);

    return rc == ERROR_SUCCESS;
}

typedef struct _CHKDSK_OPTIONS {
    UCHAR       Major;
    UCHAR       Minor;
    ULONG       Flags;
} CHKDSK_OPTIONS, *PCHKDSK_OPTIONS;

#define CHKDSK_FLAG_VERBOSE         0x00000001      /* /v */
#define CHKDSK_FLAG_RECOVER         0x00000006      /* /r */
#define CHKDSK_FLAG_DISMOUNT        0x00000100      /* /x */

/* exit codes of chkdsk */
#define CHKDSK_EXIT_SUCCESS         0
#define CHKDSK_EXIT_ERRS_FIXED      1
#define CHKDSK_EXIT_COULD_NOT_CHK   3   /* or errors are left on the disk */

/* bits in the exit code of e2fsck */
#define E2FSCK_NONDESTRUCT          0x01    /* errors were corrected */
#define E2FSCK_UNCORRECTED          0x04
#define E2FSCK_FAILED               0xF8

#define SUPERBLOCK_READ             4096
#define SUPERBLOCK_MAGIC            1080

static void Print(PCSTR Text)
{
    HANDLE Handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD Bytes;

    if (Handle && Handle != INVALID_HANDLE_VALUE) {
        WriteFile(Handle, Text, (DWORD)strlen(Text), &Bytes, NULL);
    }
}

/* \\.\ is the same directory as \??\, but works with all functions */
static DWORD GetDevicePath(PCWSTR Volume, PWSTR Device, size_t Count)
{
    PCWSTR Prefix = L"";

    if (wcsncmp(Volume, L"\\??\\", 4) == 0) {
        Prefix = L"\\\\.\\";
        Volume += 4;
    } else if (Volume[0] == L'\\' && Volume[1] != L'\\') {
        Prefix = L"\\\\.\\GLOBALROOT";
    }
    if (wcslen(Prefix) + wcslen(Volume) >= Count || wcschr(Volume, L'"')) {
        return ERROR_INVALID_PARAMETER;
    }
    wcscpy(Device, Prefix);
    wcscat(Device, Volume);

    return ERROR_SUCCESS;
}

/*
 * chkdsk calls this for all volumes that Windows doesn't know, like the ones
 * of other encryption programs. Such a volume can still have old backups of an
 * ext superblock, and e2fsck would then use these to "repair" it. So only
 * volumes that have the superblock in the normal place are accepted.
 */
static DWORD CheckSuperblock(PCWSTR Device, PBOOL Found)
{
    HANDLE Handle;
    PUCHAR Buffer;
    DWORD Bytes = 0, rc = ERROR_SUCCESS;

    *Found = FALSE;

    Buffer = (PUCHAR)VirtualAlloc(NULL, SUPERBLOCK_READ, MEM_COMMIT,
                                  PAGE_READWRITE);
    if (Buffer == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    Handle = CreateFileW(Device, GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, 0, NULL);
    if (Handle == INVALID_HANDLE_VALUE) {
        rc = GetLastError();
    } else {
        if (!ReadFile(Handle, Buffer, SUPERBLOCK_READ, &Bytes, NULL)) {
            rc = GetLastError();
        }
        CloseHandle(Handle);
    }
    if (rc == ERROR_SUCCESS && Bytes == SUPERBLOCK_READ) {
        *Found = Buffer[SUPERBLOCK_MAGIC] == 0x53 &&
                 Buffer[SUPERBLOCK_MAGIC + 1] == 0xEF &&
                 memcmp(Buffer, "LUKS\xba\xbe", 6) != 0;
    }
    VirtualFree(Buffer, 0, MEM_RELEASE);

    return rc;
}

/* runs e2fsck in the same console, returns a Win32 error code */
static DWORD RunE2fsck(PCWSTR Device, BOOL Fix, ULONG Flags, PDWORD ExitCode)
{
    STARTUPINFOW Startup;
    PROCESS_INFORMATION Process;
    WCHAR Program[MAX_PATH + 16], Command[2 * MAX_PATH + 64];
    UINT Length;
    DWORD rc = ERROR_SUCCESS;

    Length = GetSystemDirectoryW(Program, MAX_PATH);
    if (Length == 0 || Length >= MAX_PATH) {
        return ERROR_PATH_NOT_FOUND;
    }
    wcscat(Program, L"\\e2fsck.exe");

    swprintf(Command, sizeof(Command) / sizeof(Command[0]),
             L"e2fsck -f %ls%ls \"%ls\"", Fix ? L"-y" : L"-n",
             (Flags & CHKDSK_FLAG_VERBOSE) ? L" -v" : L"", Device);

    /* e2fsck invalidates open files if this is set, see volume_io.c */
    SetEnvironmentVariableW(L"E2FSCK_DISMOUNT",
                            (Flags & CHKDSK_FLAG_DISMOUNT) ? L"1" : NULL);

    memset(&Startup, 0, sizeof(Startup));
    Startup.cb = sizeof(Startup);
    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    Startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    Startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    /* no new window if this is not called from a console program */
    if (!CreateProcessW(Program, Command, NULL, NULL, TRUE,
                        GetConsoleWindow() ? 0 : CREATE_NO_WINDOW,
                        NULL, NULL, &Startup, &Process)) {
        return GetLastError();
    }

    WaitForSingleObject(Process.hProcess, INFINITE);
    if (!GetExitCodeProcess(Process.hProcess, ExitCode)) {
        rc = GetLastError();
    }
    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);

    return rc;
}

BOOL WINAPI ChkdskEx(PDSTRING Volume, PVOID Message, BOOLEAN Fix,
                     PCHKDSK_OPTIONS Options, PULONG ExitStatus)
{
    ULONG Flags = Options ? Options->Flags : 0;
    ULONG Status = CHKDSK_EXIT_COULD_NOT_CHK;
    WCHAR Device[MAX_PATH];
    DWORD ExitCode = 0, rc;
    BOOL Found = FALSE;

    UNREFERENCED_PARAMETER(Message);

    if (Volume == NULL || Volume->String == NULL) {
        rc = ERROR_INVALID_PARAMETER;
    } else {
        rc = GetDevicePath(Volume->String, Device, MAX_PATH);
    }
    if (rc == ERROR_SUCCESS) {
        rc = CheckSuperblock(Device, &Found);
        if (rc) {
            Print("The volume could not be read.\r\n");
        } else if (!Found) {
            Print("No ext2, ext3 or ext4 filesystem was found. If there was "
                  "one and its\r\nsuperblock is damaged, use e2fsck.\r\n");
            rc = ERROR_UNRECOGNIZED_VOLUME;
        }
    }
    if (rc == ERROR_SUCCESS) {
        if (Flags & CHKDSK_FLAG_RECOVER) {
            Print("The search for bad sectors is not supported, "
                  "only the filesystem is checked.\r\n");
        }
        rc = RunE2fsck(Device, Fix, Flags, &ExitCode);
        if (rc) {
            Print("e2fsck.exe could not be started.\r\n");
        }
    }

    if (rc == ERROR_SUCCESS) {
        if (ExitCode == 0) {
            Status = CHKDSK_EXIT_SUCCESS;
        } else if (ExitCode == E2FSCK_NONDESTRUCT) {
            Status = CHKDSK_EXIT_ERRS_FIXED;
        } else if (!Fix && ExitCode == E2FSCK_UNCORRECTED) {
            Print("\r\nErrors were found. Run chkdsk with /f to repair "
                  "them.\r\n");
        }
        if (ExitCode & E2FSCK_FAILED) {
            rc = ERROR_GEN_FAILURE;
        }
    }

    if (ExitStatus) {
        *ExitStatus = Status;
    }
    SetLastError(rc);

    return rc == ERROR_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE Instance, DWORD Reason, LPVOID Reserved)
{
    UNREFERENCED_PARAMETER(Reserved);

    if (Reason == DLL_PROCESS_ATTACH) {
        Module = Instance;
        DisableThreadLibraryCalls(Instance);
    }
    return TRUE;
}
