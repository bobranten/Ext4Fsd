/*
 * uext.c: lets format.com create ext2, ext3 and ext4 filesystems.
 *
 * For "format X: /fs:NAME" Windows loads UNAME.DLL from the system directory
 * and calls its FormatEx function. The same binary is installed as uext2.dll,
 * uext3.dll and uext4.dll, the file name selects the type of filesystem.
 *
 * The interface is not documented by Microsoft. What is used here is the same
 * as in ubtrfs.dll of WinBtrfs, https://github.com/maharmstone/btrfs
 *
 * The list in the format dialog of the Explorer is fixed, it is not possible
 * to add a filesystem there.
 */

#include <windows.h>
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

BOOL WINAPI DllMain(HINSTANCE Instance, DWORD Reason, LPVOID Reserved)
{
    UNREFERENCED_PARAMETER(Reserved);

    if (Reason == DLL_PROCESS_ATTACH) {
        Module = Instance;
        DisableThreadLibraryCalls(Instance);
    }
    return TRUE;
}
