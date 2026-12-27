/*
 * volume.h: formatting of a Windows volume as ext2, ext3 or ext4.
 */

#ifndef _VOLUME_H_
#define _VOLUME_H_

#include <windows.h>
#include "mkext.h"

#ifdef __cplusplus
extern "C" {
#endif

/* called with 0 to 100, return FALSE to cancel */
typedef BOOL (CALLBACK *EXT_FORMAT_PROGRESS)(PVOID Context, ULONG Percent);

typedef struct _EXT_FORMAT {
    PCWSTR              Volume;     /* NT path: \??\X: or \Device\... */
    PCWSTR              Label;      /* optional */
    int                 Version;    /* 2, 3 or 4 */
    ULONG               BlockSize;  /* 0 for default */
    BOOL                Quick;      /* don't overwrite the free space */
    BOOL                Force;      /* dismount even if files are open */
    EXT_FORMAT_PROGRESS Progress;   /* optional */
    PVOID               Context;
} EXT_FORMAT, *PEXT_FORMAT;

/* returns a Win32 error code */
DWORD ExtFormatVolume(const EXT_FORMAT *Format);

#ifdef __cplusplus
}
#endif

#endif /* _VOLUME_H_ */
