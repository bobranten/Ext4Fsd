/*
 * volume_io.c: access to Windows volumes for e2fsck.
 *
 * This replaces unix_io.c of e2fsprogs. The windows_io.c that is a part of
 * e2fsprogs is made for mke2fs and image files: it doesn't lock the volume, so
 * the filesystem driver could write its cached metadata on top of a repair.
 *
 * e2fsck opens and closes the filesystem more than once. The volume is only
 * opened the first time and stays locked until the program ends, so nothing
 * can mount it between two passes.
 *
 * Before anything is written the volume is locked. This is refused if files
 * are open on it, if it has a filesystem that isn't ext2, ext3 or ext4, or if
 * it is encrypted with BitLocker. If the environment variable E2FSCK_DISMOUNT
 * is set the open files are invalidated instead, like chkdsk /x does it.
 *
 * This file may be redistributed under the terms of the GNU Public License.
 */

#include <windows.h>
#include <winioctl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "ext2_fs.h"
#include "ext2fs.h"

#define EXT2_ET_MAGIC_VOLUME_IO_CHANNEL  0x10ee

/* a write-through cache, reading single blocks from a USB disk is slow */
#define CHUNK_SIZE      (64 * 1024)
#define CHUNKS          512

#define LOCK_RETRIES    10

typedef struct volume {
    struct volume      *next;
    char                name[MAX_PATH];     /* as given by the user */
    char                path[MAX_PATH];     /* for CreateFile */
    HANDLE              handle;
    int                 is_volume;          /* 0 for an image file */
    int                 writable;
    int                 locked;
    DWORD               sector;
    uint64_t            size;
    unsigned char      *cache;              /* CHUNKS * CHUNK_SIZE bytes */
    uint64_t            chunk[CHUNKS];      /* number of the chunk + 1 */
    unsigned char      *bounce;             /* CHUNK_SIZE bytes */
} volume;

typedef struct channel_data {
    int                     magic;
    volume                 *vol;
    uint64_t                offset;
    struct struct_io_stats  stats;
} channel_data;

io_manager unix_io_manager;

static volume *volumes;

static errcode_t volume_error(DWORD rc)
{
    switch (rc) {
    case ERROR_SUCCESS:
        return 0;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        return ENOENT;
    case ERROR_ACCESS_DENIED:
        return EACCES;
    case ERROR_WRITE_PROTECT:
        return EROFS;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return EBUSY;
    case ERROR_NOT_ENOUGH_MEMORY:
        return ENOMEM;
    }
    return EIO;
}

static DWORD control(HANDLE handle, DWORD code, void *out, DWORD size)
{
    DWORD bytes;

    if (DeviceIoControl(handle, code, NULL, 0, out, size, &bytes, NULL)) {
        return ERROR_SUCCESS;
    }
    return GetLastError();
}

/* "X:" and "X:\" are changed to "\\.\X:", everything else is left as it is */
static int volume_path(const char *name, char *path)
{
    if (((name[0] >= 'A' && name[0] <= 'Z') ||
         (name[0] >= 'a' && name[0] <= 'z')) && name[1] == ':' &&
        (name[2] == 0 || (name[2] == '\\' && name[3] == 0))) {
        sprintf(path, "\\\\.\\%c:", name[0]);
        return 1;
    }
    if (strlen(name) >= MAX_PATH) {
        return 0;
    }
    strcpy(path, name);
    return 1;
}

static HANDLE open_handle(const char *path, int writable)
{
    return CreateFileA(path, GENERIC_READ | (writable ? GENERIC_WRITE : 0),
                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_FLAG_NO_BUFFERING, NULL);
}

static int is_volume(const char *path)
{
    return strncmp(path, "\\\\.\\", 4) == 0;
}

/* all access to the disk goes through here, everything must be aligned */
static DWORD transfer(volume *vol, uint64_t offset, void *buffer,
                      DWORD length, int write)
{
    LARGE_INTEGER position;
    DWORD bytes;
    BOOL ok;

    position.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(vol->handle, position, NULL, FILE_BEGIN)) {
        return GetLastError();
    }
    if (write) {
        ok = WriteFile(vol->handle, buffer, length, &bytes, NULL);
    } else {
        ok = ReadFile(vol->handle, buffer, length, &bytes, NULL);
    }
    if (!ok) {
        return GetLastError();
    }
    if (bytes != length) {
        return write ? ERROR_WRITE_FAULT : ERROR_HANDLE_EOF;
    }
    return ERROR_SUCCESS;
}

/*
 * Only the file system names below may be written to. A volume without a
 * filesystem Windows knows is accepted since a damaged one looks like that.
 */
static int check_filesystem(volume *vol)
{
    static const WCHAR *names[] = { L"EXT2", L"EXT3", L"EXT4", L"RAW" };
    WCHAR name[MAX_PATH + 1];
    DWORD rc;
    int i;

    /* also set for a volume that is locked, Windows shows it as RAW then */
    rc = transfer(vol, 0, vol->bounce, vol->sector, 0);
    if (rc == ERROR_SUCCESS && memcmp(vol->bounce + 3, "-FVE-FS-", 8) == 0) {
        fprintf(stderr, "%s is encrypted with BitLocker, "
                "it will not be changed.\n", vol->name);
        return 0;
    }

    if (!GetVolumeInformationByHandleW(vol->handle, NULL, 0, NULL, NULL, NULL,
                                       name, MAX_PATH + 1)) {
        rc = GetLastError();
        if (rc == ERROR_UNRECOGNIZED_VOLUME) {
            return 1;
        }
        fprintf(stderr, "Can't find out what filesystem %s has (error %lu), "
                "it will not be changed.\n", vol->name, rc);
        return 0;
    }

    for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        if (lstrcmpiW(name, names[i]) == 0) {
            return 1;
        }
    }

    fprintf(stderr, "%s has the filesystem %ls and not ext2, ext3 or ext4, "
            "it will not be changed.\n", vol->name, name);
    return 0;
}

static DWORD lock_volume(volume *vol, int retries)
{
    DWORD rc;

    /* somebody like an antivirus might have a file open for a moment */
    while ((rc = control(vol->handle, FSCTL_LOCK_VOLUME, NULL, 0)) != 0 &&
           --retries > 0) {
        Sleep(200);
    }
    vol->locked = (rc == ERROR_SUCCESS);
    return rc;
}

/* dismounts the volume, it is mounted again when the new handle is opened */
static DWORD remount_volume(volume *vol)
{
    DWORD rc;

    rc = control(vol->handle, FSCTL_DISMOUNT_VOLUME, NULL, 0);
    CloseHandle(vol->handle);
    vol->locked = 0;
    vol->handle = INVALID_HANDLE_VALUE;
    if (rc == ERROR_SUCCESS) {
        vol->handle = open_handle(vol->path, 1);
        if (vol->handle == INVALID_HANDLE_VALUE) {
            rc = GetLastError();
        }
    }
    return rc;
}

/*
 * Returns ERROR_SUCCESS if the volume is locked and the filesystem driver has
 * nothing in its cache that it could write to the disk later.
 *
 * A dismount writes everything to the disk, but after that the volume is not
 * locked any more and any program could mount it again. So it is dismounted
 * first, and then the new mount, that has not changed anything, is locked as
 * long as the volume is repaired. close_volume dismounts it once more, since
 * the driver doesn't know what was changed.
 */
static DWORD acquire_volume(volume *vol)
{
    DWORD rc;

    rc = lock_volume(vol, LOCK_RETRIES);
    if (rc && getenv("E2FSCK_DISMOUNT") == NULL) {
        return rc;
    }
    rc = remount_volume(vol);
    if (rc == ERROR_SUCCESS) {
        rc = lock_volume(vol, LOCK_RETRIES);
    }
    return rc;
}

static void close_volume(volume *vol)
{
    if (vol->handle != INVALID_HANDLE_VALUE) {
        if (vol->writable) {
            FlushFileBuffers(vol->handle);
            if (vol->locked) {
                control(vol->handle, FSCTL_DISMOUNT_VOLUME, NULL, 0);
            }
        }
        if (vol->locked) {
            control(vol->handle, FSCTL_UNLOCK_VOLUME, NULL, 0);
        }
        CloseHandle(vol->handle);
        vol->handle = INVALID_HANDLE_VALUE;
    }
    vol->locked = 0;
    vol->writable = 0;
}

static void close_all_volumes(void)
{
    volume *vol;

    for (vol = volumes; vol; vol = vol->next) {
        close_volume(vol);
    }
}

static errcode_t open_volume(volume *vol, int writable)
{
    GET_LENGTH_INFORMATION length;
    DISK_GEOMETRY geometry;
    LARGE_INTEGER size;
    DWORD rc;

    if (vol->handle != INVALID_HANDLE_VALUE) {
        if (vol->writable || !writable) {
            return 0;
        }
        close_volume(vol);
    }

    memset(vol->chunk, 0, sizeof(vol->chunk));
    vol->is_volume = is_volume(vol->path);
    vol->sector = 4096;

    vol->handle = open_handle(vol->path, writable);
    if (vol->handle == INVALID_HANDLE_VALUE) {
        rc = GetLastError();
        if (rc == ERROR_ACCESS_DENIED && vol->is_volume) {
            fprintf(stderr, "Access to %s is denied, this program has to be "
                    "run as administrator.\n", vol->name);
        }
        return volume_error(rc);
    }

    if (!vol->is_volume) {
        if (!GetFileSizeEx(vol->handle, &size)) {
            rc = GetLastError();
            goto failed;
        }
        vol->size = (uint64_t)size.QuadPart;
        vol->writable = writable;
        return 0;
    }

    rc = control(vol->handle, IOCTL_DISK_GET_DRIVE_GEOMETRY,
                 &geometry, sizeof(geometry));
    if (rc == ERROR_SUCCESS) {
        rc = control(vol->handle, IOCTL_DISK_GET_LENGTH_INFO,
                     &length, sizeof(length));
    }
    if (rc) {
        goto failed;
    }
    vol->sector = geometry.BytesPerSector;
    vol->size = (uint64_t)length.Length.QuadPart;
    if (vol->sector < 512 || vol->sector > CHUNK_SIZE ||
        (vol->sector & (vol->sector - 1))) {
        rc = ERROR_NOT_SUPPORTED;
        goto failed;
    }

    if (writable) {

        if (strnicmp(vol->path, "\\\\.\\PhysicalDrive", 17) == 0) {
            fprintf(stderr, "%s is a whole disk, use the name of a volume.\n",
                    vol->name);
            rc = ERROR_ACCESS_DENIED;
            goto failed;
        }
        rc = control(vol->handle, IOCTL_DISK_IS_WRITABLE, NULL, 0);
        if (rc == ERROR_WRITE_PROTECT) {
            goto failed;
        }
        if (!check_filesystem(vol)) {
            rc = ERROR_ACCESS_DENIED;
            goto failed;
        }
        rc = acquire_volume(vol);
        if (rc) {
            fprintf(stderr, "%s is in use. Close all programs and windows "
                    "that use it and try again.\n", vol->name);
            rc = ERROR_SHARING_VIOLATION;
            goto failed;
        }

    } else if (lock_volume(vol, 1)) {

        /* the lock would have written the cache of the driver to the disk */
        fprintf(stderr, "Warning: %s is in use, errors that don't exist might "
                "be reported.\n", vol->name);
    }

    /* filesystems hide the sectors after their own end, ignore errors */
    control(vol->handle, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0);

    vol->writable = writable;
    return 0;

failed:
    close_volume(vol);
    return volume_error(rc);
}

/* returns the volume with this name, it is not opened yet if it is new */
static errcode_t find_volume(const char *name, volume **ret)
{
    volume *vol;

    for (vol = volumes; vol; vol = vol->next) {
        if (strcmp(vol->name, name) == 0) {
            *ret = vol;
            return 0;
        }
    }

    vol = calloc(1, sizeof(volume));
    if (vol == NULL) {
        return EXT2_ET_NO_MEMORY;
    }
    if (strlen(name) >= MAX_PATH || !volume_path(name, vol->path)) {
        free(vol);
        return EXT2_ET_BAD_DEVICE_NAME;
    }
    strcpy(vol->name, name);
    vol->handle = INVALID_HANDLE_VALUE;

    /* page aligned, that is enough for all sector sizes */
    vol->cache = VirtualAlloc(NULL, (CHUNKS + 1) * CHUNK_SIZE, MEM_COMMIT,
                              PAGE_READWRITE);
    if (vol->cache == NULL) {
        free(vol);
        return EXT2_ET_NO_MEMORY;
    }
    vol->bounce = vol->cache + CHUNKS * CHUNK_SIZE;

    if (volumes == NULL) {
        atexit(close_all_volumes);
    }
    vol->next = volumes;
    volumes = vol;
    *ret = vol;
    return 0;
}

/* the part of [offset, offset + length) that is in one chunk */
static DWORD chunk_part(uint64_t offset, uint64_t length)
{
    DWORD part = CHUNK_SIZE - (DWORD)(offset % CHUNK_SIZE);

    return length < part ? (DWORD)length : part;
}

/* reads whole sectors, without the cache */
static DWORD read_sectors(volume *vol, uint64_t offset, unsigned char *buffer,
                          DWORD length)
{
    uint64_t start = offset & ~(uint64_t)(vol->sector - 1);
    uint64_t end = (offset + length + vol->sector - 1) &
                   ~(uint64_t)(vol->sector - 1);
    DWORD rc;

    rc = transfer(vol, start, vol->bounce, (DWORD)(end - start), 0);
    if (rc == ERROR_SUCCESS) {
        memcpy(buffer, vol->bounce + (offset - start), length);
    }
    return rc;
}

static DWORD read_volume(channel_data *data, uint64_t offset,
                         unsigned char *buffer, uint64_t length,
                         uint64_t *done)
{
    volume *vol = data->vol;
    unsigned char *cache;
    uint64_t chunk, start;
    DWORD part, size, i, rc;

    *done = 0;
    while (length) {
        if (offset >= vol->size) {
            return ERROR_HANDLE_EOF;
        }
        part = chunk_part(offset, length);
        if (part > vol->size - offset) {
            part = (DWORD)(vol->size - offset);
        }
        chunk = offset / CHUNK_SIZE;
        start = chunk * CHUNK_SIZE;
        i = (DWORD)(chunk % CHUNKS);
        cache = vol->cache + (size_t)i * CHUNK_SIZE;

        if (vol->chunk[i] == chunk + 1) {
            data->stats.cache_hits++;
        } else {
            data->stats.cache_misses++;
            size = CHUNK_SIZE;
            if (size > vol->size - start) {
                size = (DWORD)(vol->size - start);
            }
            vol->chunk[i] = 0;
            /* the size of an image file can be anything */
            if (size % vol->sector == 0 &&
                transfer(vol, start, cache, size, 0) == ERROR_SUCCESS) {
                vol->chunk[i] = chunk + 1;
            }
        }

        if (vol->chunk[i]) {
            memcpy(buffer, cache + (offset - start), part);
        } else if (vol->is_volume) {
            /* a bad sector, read only what was asked for */
            rc = read_sectors(vol, offset, buffer, part);
            if (rc) {
                return rc;
            }
        } else {
            LARGE_INTEGER position;
            DWORD bytes;

            /* the end of an image file, only complete reads are used */
            position.QuadPart = (LONGLONG)start;
            if (!SetFilePointerEx(vol->handle, position, NULL, FILE_BEGIN) ||
                !ReadFile(vol->handle, vol->bounce, CHUNK_SIZE, &bytes,
                          NULL)) {
                return GetLastError();
            }
            if (bytes < offset - start + part) {
                return ERROR_HANDLE_EOF;
            }
            memcpy(buffer, vol->bounce + (offset - start), part);
        }

        offset += part;
        buffer += part;
        length -= part;
        *done += part;
    }

    return ERROR_SUCCESS;
}

static DWORD write_volume(channel_data *data, uint64_t offset,
                          const unsigned char *buffer, uint64_t length,
                          uint64_t *done)
{
    volume *vol = data->vol;
    uint64_t chunk, start, end;
    DWORD part, i, rc;

    *done = 0;
    while (length) {
        part = chunk_part(offset, length);
        start = offset & ~(uint64_t)(vol->sector - 1);
        end = (offset + part + vol->sector - 1) &
              ~(uint64_t)(vol->sector - 1);

        if (vol->is_volume && end > vol->size) {
            return ERROR_HANDLE_EOF;
        }

        /* keep the rest of a sector that is only written in part */
        if (start != offset || end != offset + part) {
            uint64_t bytes;

            memset(vol->bounce, 0, (size_t)(end - start));
            if (vol->is_volume) {
                rc = transfer(vol, start, vol->bounce, (DWORD)(end - start), 0);
            } else {
                unsigned char *old = malloc((size_t)(end - start));

                if (old == NULL) {
                    return ERROR_NOT_ENOUGH_MEMORY;
                }
                memset(old, 0, (size_t)(end - start));
                rc = read_volume(data, start, old, end - start, &bytes);
                if (rc == ERROR_HANDLE_EOF) {
                    rc = ERROR_SUCCESS;
                }
                memcpy(vol->bounce, old, (size_t)(end - start));
                free(old);
            }
            if (rc) {
                return rc;
            }
        }
        memcpy(vol->bounce + (offset - start), buffer, part);

        chunk = offset / CHUNK_SIZE;
        i = (DWORD)(chunk % CHUNKS);

        rc = transfer(vol, start, vol->bounce, (DWORD)(end - start), 1);
        if (rc) {
            if (vol->chunk[i] == chunk + 1) {
                vol->chunk[i] = 0;
            }
            return rc;
        }
        if (vol->chunk[i] == chunk + 1) {
            memcpy(vol->cache + (size_t)i * CHUNK_SIZE + offset % CHUNK_SIZE,
                   buffer, part);
        }

        if (!vol->is_volume && end > vol->size) {
            /* the image file has grown */
            vol->size = end;
            vol->chunk[i] = 0;
        }

        offset += part;
        buffer += part;
        length -= part;
        *done += part;
    }

    return ERROR_SUCCESS;
}

#define GET_DATA(channel, data) \
    EXT2_CHECK_MAGIC(channel, EXT2_ET_MAGIC_IO_CHANNEL); \
    data = (channel_data *)(channel)->private_data; \
    EXT2_CHECK_MAGIC(data, EXT2_ET_MAGIC_VOLUME_IO_CHANNEL)

#ifndef EXT2_CHECK_MAGIC
#define EXT2_CHECK_MAGIC(struct, code) \
    if ((struct)->magic != (code)) return (code)
#endif

static errcode_t volume_open(const char *name, int flags, io_channel *channel)
{
    io_channel io = NULL;
    channel_data *data = NULL;
    volume *vol;
    errcode_t rc;

    if (name == NULL) {
        return EXT2_ET_BAD_DEVICE_NAME;
    }

    rc = find_volume(name, &vol);
    if (rc == 0) {
        rc = open_volume(vol, (flags & IO_FLAG_RW) != 0);
    }
    if (rc) {
        return rc;
    }

    io = calloc(1, sizeof(*io));
    data = calloc(1, sizeof(*data));
    if (io) {
        io->name = strdup(name);
    }
    if (io == NULL || data == NULL || io->name == NULL) {
        if (io) {
            free(io->name);
        }
        free(io);
        free(data);
        return EXT2_ET_NO_MEMORY;
    }

    data->magic = EXT2_ET_MAGIC_VOLUME_IO_CHANNEL;
    data->vol = vol;
    data->stats.num_fields = 4;

    io->magic = EXT2_ET_MAGIC_IO_CHANNEL;
    io->manager = unix_io_manager;
    io->private_data = data;
    io->block_size = 1024;
    io->refcount = 1;
    if (vol->is_volume) {
        io->flags |= CHANNEL_FLAGS_BLOCK_DEVICE;
    }

    *channel = io;
    return 0;
}

static errcode_t volume_flush(io_channel channel)
{
    channel_data *data;
    DWORD rc;

    GET_DATA(channel, data);

    if (!data->vol->writable || FlushFileBuffers(data->vol->handle)) {
        return 0;
    }
    /* not all devices have a cache to flush */
    rc = GetLastError();
    if (rc == ERROR_INVALID_FUNCTION || rc == ERROR_NOT_SUPPORTED) {
        return 0;
    }
    return volume_error(rc);
}

static errcode_t volume_close(io_channel channel)
{
    channel_data *data;
    errcode_t rc;

    GET_DATA(channel, data);

    if (--channel->refcount > 0) {
        return 0;
    }

    /* the volume itself stays open and locked until the program ends */
    rc = volume_flush(channel);
    free(channel->name);
    free(data);
    free(channel);
    return rc;
}

static errcode_t volume_set_blksize(io_channel channel, int blksize)
{
    channel_data *data;

    GET_DATA(channel, data);
    channel->block_size = blksize;
    return 0;
}

/* a negative count is a number of bytes */
static uint64_t byte_count(io_channel channel, int count)
{
    return count < 0 ? (uint64_t)-(int64_t)count :
                       (uint64_t)count * channel->block_size;
}

static errcode_t volume_read_blk64(io_channel channel,
                                   unsigned long long block, int count,
                                   void *buffer)
{
    channel_data *data;
    uint64_t length, done;
    errcode_t retval;
    DWORD rc;

    GET_DATA(channel, data);

    length = byte_count(channel, count);
    rc = read_volume(data, block * channel->block_size + data->offset,
                     buffer, length, &done);
    data->stats.bytes_read += done;
    if (rc == ERROR_SUCCESS) {
        return 0;
    }

    memset((char *)buffer + done, 0, (size_t)(length - done));
    retval = rc == ERROR_HANDLE_EOF ? EXT2_ET_SHORT_READ : volume_error(rc);
    if (channel->read_error) {
        retval = channel->read_error(channel, (unsigned long)block, count,
                                     buffer, (size_t)length, (int)done,
                                     retval);
    }
    return retval;
}

static errcode_t volume_write_blk64(io_channel channel,
                                    unsigned long long block, int count,
                                    const void *buffer)
{
    channel_data *data;
    uint64_t length, done;
    errcode_t retval;
    DWORD rc;

    GET_DATA(channel, data);

    if (!data->vol->writable) {
        return EXT2_ET_RO_FILSYS;
    }

    length = byte_count(channel, count);
    rc = write_volume(data, block * channel->block_size + data->offset,
                      buffer, length, &done);
    data->stats.bytes_written += done;
    if (rc == ERROR_SUCCESS) {
        return 0;
    }

    retval = rc == ERROR_HANDLE_EOF ? EXT2_ET_SHORT_WRITE : volume_error(rc);
    if (channel->write_error) {
        retval = channel->write_error(channel, (unsigned long)block, count,
                                      buffer, (size_t)length, (int)done,
                                      retval);
    }
    return retval;
}

static errcode_t volume_read_blk(io_channel channel, unsigned long block,
                                 int count, void *buffer)
{
    return volume_read_blk64(channel, block, count, buffer);
}

static errcode_t volume_write_blk(io_channel channel, unsigned long block,
                                  int count, const void *buffer)
{
    return volume_write_blk64(channel, block, count, buffer);
}

static errcode_t volume_write_byte(io_channel channel, unsigned long offset,
                                   int size, const void *buffer)
{
    channel_data *data;
    uint64_t done;

    GET_DATA(channel, data);

    if (!data->vol->writable) {
        return EXT2_ET_RO_FILSYS;
    }
    return volume_error(write_volume(data, (uint64_t)offset + data->offset,
                                     buffer, (uint64_t)size, &done));
}

static errcode_t volume_set_option(io_channel channel, const char *option,
                                   const char *arg)
{
    channel_data *data;
    unsigned long long offset;
    char *end;

    GET_DATA(channel, data);

    if (strcmp(option, "offset") == 0) {
        if (arg == NULL) {
            return EXT2_ET_INVALID_ARGUMENT;
        }
        offset = strtoull(arg, &end, 0);
        if (*end) {
            return EXT2_ET_INVALID_ARGUMENT;
        }
        data->offset = offset;
        return 0;
    }
    return EXT2_ET_INVALID_ARGUMENT;
}

static errcode_t volume_get_stats(io_channel channel, io_stats *stats)
{
    channel_data *data;

    GET_DATA(channel, data);
    if (stats) {
        *stats = &data->stats;
    }
    return 0;
}

static struct struct_io_manager volume_io_manager = {
    .magic          = EXT2_ET_MAGIC_IO_MANAGER,
    .name           = "Windows volume I/O manager",
    .open           = volume_open,
    .close          = volume_close,
    .set_blksize    = volume_set_blksize,
    .read_blk       = volume_read_blk,
    .write_blk      = volume_write_blk,
    .flush          = volume_flush,
    .write_byte     = volume_write_byte,
    .set_option     = volume_set_option,
    .get_stats      = volume_get_stats,
    .read_blk64     = volume_read_blk64,
    .write_blk64    = volume_write_blk64,
};

io_manager unix_io_manager = &volume_io_manager;

/*
 * The versions in getsize.c of e2fsprogs only know the size of partitions on
 * a MBR disk, and are linked from the library if they are missing here.
 */
errcode_t ext2fs_get_device_size2(const char *file, int blocksize,
                                  blk64_t *retblocks)
{
    volume *vol;
    errcode_t rc;

    rc = find_volume(file, &vol);
    if (rc == 0) {
        rc = open_volume(vol, 0);
    }
    if (rc == 0) {
        *retblocks = vol->size / blocksize;
    }
    return rc;
}

errcode_t ext2fs_get_device_size(const char *file, int blocksize,
                                 blk_t *retblocks)
{
    blk64_t blocks;
    errcode_t rc;

    rc = ext2fs_get_device_size2(file, blocksize, &blocks);
    if (rc == 0) {
        if (blocks >= (1ULL << 32)) {
            return EFBIG;
        }
        *retblocks = (blk_t)blocks;
    }
    return rc;
}
