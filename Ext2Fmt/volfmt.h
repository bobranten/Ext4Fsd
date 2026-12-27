/*
 * volfmt.h: interface between VolFormat and the libraries that create
 * filesystems. Any filesystem driver can add its own filesystems.
 *
 * To add a filesystem, create this key in the registry. Its name is the name
 * of the filesystem, VolFormat shows it in the list:
 *
 *   HKEY_LOCAL_MACHINE\SOFTWARE\VolFormat\FileSystems\<name>
 *
 *   Library     REG_SZ     Full path of a DLL that exports FormatVolume, of
 *                          the same architecture as Windows. Without this
 *                          value the function FormatEx in fmifs.dll is used,
 *                          Windows then loads U<name>.DLL from the system
 *                          directory, like it does for format.com.
 *   BlockSizes  REG_SZ     Optional, the block sizes to choose from, in bytes
 *                          and separated by spaces, like "1024 2048 4096".
 *   LabelMax    REG_DWORD  Optional, maximum length of the volume label in
 *                          characters, the default is 32.
 *
 * A 32-bit installer can use its own view of the registry, both are read.
 */

#ifndef _VOLFMT_H_
#define _VOLFMT_H_

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOLFMT_KEY      L"SOFTWARE\\VolFormat\\FileSystems"

#define VOLFMT_QUICK    0x00000001  /* don't overwrite the free space */
#define VOLFMT_FORCE    0x00000002  /* dismount even if files are open */

/* called with 0 to 100, return FALSE to cancel */
typedef BOOL (CALLBACK *VOLFMT_PROGRESS)(PVOID Context, ULONG Percent);

typedef struct _VOLFMT_REQUEST {
    ULONG               Size;       /* sizeof(VOLFMT_REQUEST) */
    ULONG               Flags;      /* VOLFMT_xxx */
    PCWSTR              Volume;     /* NT path: \??\X: or \Device\... */
    PCWSTR              FileSystem; /* name of the registry key */
    PCWSTR              Label;      /* empty for none */
    ULONG               BlockSize;  /* 0 for default */
    VOLFMT_PROGRESS     Progress;
    PVOID               Context;
} VOLFMT_REQUEST, *PVOLFMT_REQUEST;

/*
 * Returns a Win32 error code. It must be ERROR_ACCESS_DENIED if the volume is
 * in use and nothing has been written, VolFormat then asks the user if it can
 * try again with VOLFMT_FORCE.
 */
typedef DWORD (WINAPI *VOLFMT_FUNCTION)(const VOLFMT_REQUEST *Request);

DWORD WINAPI FormatVolume(const VOLFMT_REQUEST *Request);

#ifdef __cplusplus
}
#endif

#endif /* _VOLFMT_H_ */
