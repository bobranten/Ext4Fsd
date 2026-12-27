/*
 * mkext.h: creation of ext2, ext3 and ext4 filesystems.
 *
 * This part does not depend on Windows, all disk access is done through
 * the callbacks in MKEXT_PARAMS.
 */

#ifndef _MKEXT_H_
#define _MKEXT_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MKEXT_LABEL_MAX     16      /* bytes, not including a terminator */

/* return codes, callbacks return 0 or a positive error code of their own */
#define MKEXT_OK            0
#define MKEXT_ERR_PARAM     (-1)    /* invalid version, block or sector size */
#define MKEXT_ERR_SMALL     (-2)    /* the volume is too small */
#define MKEXT_ERR_LARGE     (-3)    /* the volume is too large */
#define MKEXT_ERR_MEMORY    (-4)

typedef struct _MKEXT_PARAMS {

    int         Version;            /* 2, 3 or 4 */
    uint64_t    VolumeSize;         /* in bytes */
    uint32_t    SectorSize;         /* 512 to 4096 */
    uint32_t    BlockSize;          /* 1024, 2048, 4096 or 0 for default */
    char        Label[MKEXT_LABEL_MAX + 1]; /* UTF-8 */
    uint8_t     Uuid[16];           /* must be random */
    uint8_t     HashSeed[16];       /* must be random */
    uint64_t    Now;                /* seconds since 1970 */
    int         ZeroAll;            /* overwrite the whole volume first */

    /* Offset and Length are always multiples of SectorSize */
    int       (*Write)(void *Context, uint64_t Offset,
                       const void *Buffer, uint32_t Length);
    /* everything written so far must be on the disk when Flush returns */
    int       (*Flush)(void *Context);
    /* optional, a non zero return value cancels the operation */
    int       (*Progress)(void *Context, unsigned Percent);
    void       *Context;

} MKEXT_PARAMS;

int MkExtFormat(const MKEXT_PARAMS *Params);

#ifdef __cplusplus
}
#endif

#endif /* _MKEXT_H_ */
