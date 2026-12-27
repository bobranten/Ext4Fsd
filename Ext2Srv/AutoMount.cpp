#include <Ext2Srv.h>
#include <winioctl.h>
#include <cfgmgr32.h>

/* definitions needed by common.h, normally supplied by the kernel headers */
typedef unsigned char __u8;
#ifndef IRP_MJ_MAXIMUM_FUNCTION
#define IRP_MJ_MAXIMUM_FUNCTION 0x1b
#endif
#include "..\Ext4Fsd\include\common.h"
#include "..\Ext2Mgr\mountmgr.h"

/* requests every volume device answers, from mountdev.h */
#define IOCTL_MOUNTDEV_QUERY_UNIQUE_ID  \
            CTL_CODE(MOUNTDEVCONTROLTYPE, 0, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MOUNTDEV_QUERY_DEVICE_NAME  \
            CTL_CODE(MOUNTDEVCONTROLTYPE, 2, METHOD_BUFFERED, FILE_ANY_ACCESS)

/*
 * Automatic assignment of drive letters
 *
 * A partition whose type Windows does not know, such as the MBR type 0x83 or
 * the GPT type "Linux filesystem data", becomes a hidden volume. The mount
 * manager is not told about hidden volumes, so they don't get a drive letter.
 *
 * The service tells the mount manager about those that contain ext2/3/4, when
 * it starts and when a disk or a volume arrives. From there on they are treated
 * like any other volume: the mount manager picks a letter and remembers it, or
 * remembers that the user has removed it. The only thing it doesn't do is to
 * notice that a hidden volume was removed, so the service cleans up after it.
 */

#define EXT2_VOLUMES_KEY    L"SYSTEM\\CurrentControlSet\\Services\\Ext2Fsd\\Volumes"
#define EXT2_MOUNTED_KEY    L"SYSTEM\\MountedDevices"
#define EXT2_MOUNT_POINT_W  L"MountPoint"

/* time to let a new disk settle, several events come for the same disk */
#define EXT2_SETTLE_TIME    1000
/* delay and number of retries after a volume could not be announced */
#define EXT2_RETRY_TIME     2000
#define EXT2_RETRY_COUNT    5

#define EXT2_NAME_LEN       MAX_PATH
#define EXT2_ID_LEN         512

typedef struct _EXT2_AUTO_VOLUME {
    struct _EXT2_AUTO_VOLUME *Next;
    WCHAR   Interface[EXT2_NAME_LEN];   /* device interface of the volume */
    WCHAR   Device[EXT2_NAME_LEN];      /* "\Device\HarddiskVolume1" */
    UCHAR   Id[EXT2_ID_LEN];            /* unique id for the mount manager */
    USHORT  IdLength;
} EXT2_AUTO_VOLUME, *PEXT2_AUTO_VOLUME;

/* a value of the mount manager's registry key */
typedef struct _EXT2_DB_VALUE {
    struct _EXT2_DB_VALUE *Next;
    WCHAR   Name[EXT2_NAME_LEN];
} EXT2_DB_VALUE, *PEXT2_DB_VALUE;

/* volumes the mount manager was told about, only used by the scanning thread */
static PEXT2_AUTO_VOLUME g_amVolumes = NULL;

static HANDLE   g_amScan = NULL;    /* a scan is requested */
static HANDLE   g_amStop = NULL;    /* the service is stopping */
static HANDLE   g_amThread = NULL;

/* Query the name of the device object and the unique id of a volume */
static BOOL
Ext2QueryDevice(PEXT2_AUTO_VOLUME AV)
{
    HANDLE  handle;
    DWORD   bytes = 0;
    BOOL    rc = FALSE;
    USHORT  buffer[EXT2_ID_LEN];    /* length in bytes followed by the data */

    /* no access is asked for, this doesn't mount the volume */
    handle = CreateFileW(AV->Interface, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    if (handle == INVALID_HANDLE_VALUE)
        return FALSE;

    if (DeviceIoControl(handle, IOCTL_MOUNTDEV_QUERY_DEVICE_NAME, NULL, 0,
                        buffer, sizeof(buffer), &bytes, NULL) &&
        buffer[0] < sizeof(AV->Device)) {
        memcpy(AV->Device, &buffer[1], buffer[0]);
        AV->Device[buffer[0] / sizeof(WCHAR)] = 0;
        if (DeviceIoControl(handle, IOCTL_MOUNTDEV_QUERY_UNIQUE_ID, NULL, 0,
                            buffer, sizeof(buffer), &bytes, NULL) &&
            buffer[0] <= sizeof(AV->Id)) {
            memcpy(AV->Id, &buffer[1], buffer[0]);
            AV->IdLength = buffer[0];
            rc = TRUE;
        }
    }

    CloseHandle(handle);
    return rc;
}

/* Query the drive letter of a device, 0 if it has none */
static WCHAR
Ext2QueryDeviceLetter(const WCHAR *Device)
{
    WCHAR   dos[] = L"A:", target[EXT2_NAME_LEN];

    /* this finds the letters defined by the mount manager as well as those
       defined by Ext2Mgr with DefineDosDevice */
    for (dos[0] = L'A'; dos[0] <= L'Z'; dos[0]++) {
        if (QueryDosDeviceW(dos, target, EXT2_NAME_LEN) &&
            _wcsicmp(target, Device) == 0) {
            return dos[0];
        }
    }

    return 0;
}

/*
 * Mount the volume and query its properties, fails if the volume is not
 * mounted by the Ext2Fsd driver.
 */

static BOOL
Ext2QueryVolume(const WCHAR *Interface, const WCHAR *Root,
                PEXT2_VOLUME_PROPERTY3 EVP)
{
    WCHAR   fs[EXT2_NAME_LEN] = {0};
    HANDLE  handle;
    DWORD   bytes = 0;
    BOOL    rc;

    if (!GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL,
                               fs, EXT2_NAME_LEN)) {
        return FALSE;
    }

    if (_wcsicmp(fs, L"EXT2") && _wcsicmp(fs, L"EXT3") &&
        _wcsicmp(fs, L"EXT4")) {
        return FALSE;
    }

    handle = CreateFileW(Interface, GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    if (handle == INVALID_HANDLE_VALUE)
        return FALSE;

    memset(EVP, 0, sizeof(EXT2_VOLUME_PROPERTY3));
    EVP->Magic = EXT2_VOLUME_PROPERTY_MAGIC;
    EVP->Command = APP_CMD_QUERY_PROPERTY3;
    rc = DeviceIoControl(handle, IOCTL_APP_VOLUME_PROPERTY,
                         EVP, sizeof(EXT2_VOLUME_PROPERTY3),
                         EVP, sizeof(EXT2_VOLUME_PROPERTY3), &bytes, NULL);
    CloseHandle(handle);

    return rc;
}

/*
 * Query the settings the user has saved for this volume with Ext2Mgr.
 *
 * Returns FALSE if there are none. Otherwise Mount tells if the volume should
 * get a drive letter and Letter which one, or 0 for any.
 */

static BOOL
Ext2QueryVolumeSettings(const __u8 *UUID, BOOL *Mount, WCHAR *Letter)
{
    WCHAR   name[50] = {0}, data[1024] = {0}, *item, *next = NULL;
    DWORD   type = 0, len = sizeof(data) - sizeof(WCHAR);
    HKEY    key;
    LONG    status;
    size_t  n = wcslen(EXT2_MOUNT_POINT_W);
    int     i;

    *Mount = FALSE;
    *Letter = 0;

    /* same format as in the driver and in Ext2Mgr */
    for (i = 0; i < 16; i++) {
        swprintf_s(&name[i * 3], 50 - i * 3, L"%c%2.2X",
                   i ? L'-' : L'{', UUID[i]);
    }
    wcscat_s(name, 50, L"}");

    status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, EXT2_VOLUMES_KEY, 0,
                           KEY_READ, &key);
    if (status != ERROR_SUCCESS)
        return FALSE;
    status = RegQueryValueExW(key, name, NULL, &type, (BYTE *)data, &len);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || type != REG_SZ)
        return FALSE;

    /* "Ext3ForceWriting;MountPoint=E:;CodePage=utf8;" */
    for (item = wcstok_s(data, L";,", &next); item;
         item = wcstok_s(NULL, L";,", &next)) {
        if (_wcsnicmp(item, EXT2_MOUNT_POINT_W, n))
            continue;
        if (item[n] == 0) {
            *Mount = TRUE;
        } else if (item[n] == L'=') {
            WCHAR c = towupper(item[n + 1]);
            *Mount = TRUE;
            if (c >= L'A' && c <= L'Z')
                *Letter = c;
        }
    }

    return TRUE;
}

static BOOL
Ext2IsLetterFree(WCHAR Letter)
{
    WCHAR   dos[] = L"A:", target[EXT2_NAME_LEN];

    if (GetLogicalDrives() & (1 << (Letter - L'A')))
        return FALSE;

    dos[0] = Letter;
    return !QueryDosDeviceW(dos, target, EXT2_NAME_LEN) &&
           GetLastError() == ERROR_FILE_NOT_FOUND;
}

/*
 * Query the values the mount manager has saved for a volume. The data is the
 * unique id of the volume, the name is one of:
 *
 *   "\DosDevices\E:"        its drive letter
 *   "\??\Volume{guid}"      its volume name
 *   "#{guid}"               it should not get a drive letter
 */

static PEXT2_DB_VALUE
Ext2QueryDatabase(HKEY Key, PEXT2_AUTO_VOLUME AV)
{
    PEXT2_DB_VALUE list = NULL, value;
    WCHAR   name[EXT2_NAME_LEN];
    UCHAR   id[EXT2_ID_LEN];
    DWORD   i, nlen, len, type;
    LONG    status;

    for (i = 0; ; i++) {
        nlen = EXT2_NAME_LEN;
        len = sizeof(id);
        status = RegEnumValueW(Key, i, name, &nlen, NULL, &type, id, &len);
        if (status == ERROR_MORE_DATA)
            continue;
        if (status != ERROR_SUCCESS)
            break;
        if (type == REG_BINARY && len == AV->IdLength &&
            memcmp(id, AV->Id, len) == 0) {
            value = new EXT2_DB_VALUE;
            wcscpy_s(value->Name, EXT2_NAME_LEN, name);
            value->Next = list;
            list = value;
        }
    }

    return list;
}

static VOID
Ext2FreeDatabase(PEXT2_DB_VALUE List)
{
    PEXT2_DB_VALUE next;

    for (; List; List = next) {
        next = List->Next;
        delete List;
    }
}

static BOOL
Ext2MountMgrControl(DWORD Code, PVOID In, DWORD InLength,
                    PVOID Out, DWORD OutLength)
{
    HANDLE  handle;
    DWORD   bytes = 0, error;
    BOOL    rc;

    handle = CreateFileW(L"\\\\.\\MountPointManager",
                         GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    if (handle == INVALID_HANDLE_VALUE)
        return FALSE;

    rc = DeviceIoControl(handle, Code, In, InLength, Out, OutLength,
                         &bytes, NULL);
    error = GetLastError();
    CloseHandle(handle);
    SetLastError(error);

    return rc;
}

static BOOL
Ext2CreateVolumeLetter(PEXT2_AUTO_VOLUME AV, WCHAR Letter)
{
    WCHAR   link[] = L"\\DosDevices\\A:";
    USHORT  llen = (USHORT)(wcslen(link) * sizeof(WCHAR));
    USHORT  dlen = (USHORT)(wcslen(AV->Device) * sizeof(WCHAR));
    UCHAR   buffer[sizeof(MOUNTMGR_CREATE_POINT_INPUT) + sizeof(link) +
                   sizeof(AV->Device)] = {0};
    PMOUNTMGR_CREATE_POINT_INPUT create = (PMOUNTMGR_CREATE_POINT_INPUT)buffer;

    link[12] = Letter;
    create->SymbolicLinkNameOffset = sizeof(MOUNTMGR_CREATE_POINT_INPUT);
    create->SymbolicLinkNameLength = llen;
    create->DeviceNameOffset = create->SymbolicLinkNameOffset + llen;
    create->DeviceNameLength = dlen;
    memcpy(buffer + create->SymbolicLinkNameOffset, link, llen);
    memcpy(buffer + create->DeviceNameOffset, AV->Device, dlen);

    if (!Ext2MountMgrControl(IOCTL_MOUNTMGR_CREATE_POINT, buffer,
                             create->DeviceNameOffset + dlen, NULL, 0)) {
        ErrLog("automount: failed to assign %C: to %S, error %u\n",
               Letter, AV->Device, GetLastError());
        return FALSE;
    }

    return TRUE;
}

/*
 * Tell the mount manager about the volume. It creates a volume name and, if
 * the volume has none, a drive letter by the same rules as for other volumes.
 */

static BOOL
Ext2AnnounceVolume(PEXT2_AUTO_VOLUME AV)
{
    USHORT  dlen = (USHORT)(wcslen(AV->Device) * sizeof(WCHAR));
    UCHAR   buffer[sizeof(MOUNTMGR_TARGET_NAME) + sizeof(AV->Device)] = {0};
    PMOUNTMGR_TARGET_NAME target = (PMOUNTMGR_TARGET_NAME)buffer;

    target->DeviceNameLength = dlen;
    memcpy(target->DeviceName, AV->Device, dlen);
    if (!Ext2MountMgrControl(IOCTL_MOUNTMGR_VOLUME_ARRIVAL_NOTIFICATION, buffer,
                             FIELD_OFFSET(MOUNTMGR_TARGET_NAME, DeviceName) +
                             dlen, NULL, 0)) {
        ErrLog("automount: failed to announce %S, error %u\n",
               AV->Device, GetLastError());
        return FALSE;
    }

    MsgLog("automount: announced %S\n", AV->Device);
    return TRUE;
}

/*
 * Delete the drive letter and the volume name of a volume that is gone
 *
 * They have to be deleted one by one by their names. The mount manager can't
 * look up a device that no longer exists, and it still remembers the unique id
 * from each time the volume was connected.
 *
 * Deleting them also tells the mount manager to forget the letter and to not
 * assign one again. That is only right when the user does it, so restore what
 * was saved for the volume.
 */

static VOID
Ext2DeleteVolumePoints(PEXT2_AUTO_VOLUME AV)
{
    MOUNTMGR_MOUNT_POINT    all = {0}, *point, *del;
    PMOUNTMGR_MOUNT_POINTS  points;
    UCHAR   buffer[sizeof(MOUNTMGR_MOUNT_POINT) +
                   EXT2_NAME_LEN * sizeof(WCHAR)];
    UCHAR   deleted[4096];
    DWORD   size = 0x10000, error;
    size_t  dlen = wcslen(AV->Device) * sizeof(WCHAR);
    ULONG   i;
    HKEY    key = NULL;
    PEXT2_DB_VALUE saved = NULL, now = NULL, v, w;

    while (TRUE) {
        points = (PMOUNTMGR_MOUNT_POINTS) new UCHAR[size];
        if (Ext2MountMgrControl(IOCTL_MOUNTMGR_QUERY_POINTS, &all, sizeof(all),
                                points, size)) {
            break;
        }
        error = GetLastError();
        delete [] (UCHAR *)points;
        if (error != ERROR_MORE_DATA || size >= 0x1000000) {
            ErrLog("automount: failed to query mount points, error %u\n",
                   error);
            return;
        }
        size *= 2;
    }

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, EXT2_MOUNTED_KEY, 0,
                      KEY_READ | KEY_WRITE, &key) == ERROR_SUCCESS) {
        saved = Ext2QueryDatabase(key, AV);
    } else {
        key = NULL;
    }

    for (i = 0; i < points->NumberOfMountPoints; i++) {
        point = &points->MountPoints[i];
        if (point->DeviceNameLength != dlen ||
            _wcsnicmp((WCHAR *)((UCHAR *)points + point->DeviceNameOffset),
                      AV->Device, dlen / sizeof(WCHAR)) ||
            point->SymbolicLinkNameLength > EXT2_NAME_LEN * sizeof(WCHAR)) {
            continue;
        }
        memset(buffer, 0, sizeof(buffer));
        del = (PMOUNTMGR_MOUNT_POINT)buffer;
        del->SymbolicLinkNameOffset = sizeof(MOUNTMGR_MOUNT_POINT);
        del->SymbolicLinkNameLength = point->SymbolicLinkNameLength;
        memcpy(buffer + del->SymbolicLinkNameOffset,
               (UCHAR *)points + point->SymbolicLinkNameOffset,
               point->SymbolicLinkNameLength);
        /* this reports an error since the device is gone, but the link is
           deleted */
        Ext2MountMgrControl(IOCTL_MOUNTMGR_DELETE_POINTS, buffer,
                            del->SymbolicLinkNameOffset +
                            del->SymbolicLinkNameLength,
                            deleted, sizeof(deleted));
    }

    if (key) {
        now = Ext2QueryDatabase(key, AV);
        for (v = now; v; v = v->Next) {
            for (w = saved; w && _wcsicmp(v->Name, w->Name); w = w->Next);
            if (!w)
                RegDeleteValueW(key, v->Name);
        }
        for (v = saved; v; v = v->Next) {
            RegSetValueExW(key, v->Name, 0, REG_BINARY, AV->Id, AV->IdLength);
        }
        Ext2FreeDatabase(now);
        Ext2FreeDatabase(saved);
        RegCloseKey(key);
    }

    delete [] (UCHAR *)points;
}

/*
 * Tell the mount manager about the volume if it contains ext2/3/4
 *
 * Returns FALSE if this failed and should be tried again.
 */

static BOOL
Ext2AutoMountVolume(const WCHAR *Interface)
{
    EXT2_VOLUME_PROPERTY3 EVP;
    PEXT2_AUTO_VOLUME AV, old, *link;
    WCHAR   root[EXT2_NAME_LEN], name[EXT2_NAME_LEN];
    WCHAR   letter = 0;
    BOOL    mount = FALSE, known, rc = TRUE;

    if (wcslen(Interface) + 2 > EXT2_NAME_LEN)
        return TRUE;

    AV = new EXT2_AUTO_VOLUME;
    memset(AV, 0, sizeof(EXT2_AUTO_VOLUME));
    wcscpy_s(AV->Interface, EXT2_NAME_LEN, Interface);
    wcscpy_s(root, EXT2_NAME_LEN, Interface);
    wcscat_s(root, EXT2_NAME_LEN, L"\\");

    if (!Ext2QueryDevice(AV))
        goto errorout;

    for (link = &g_amVolumes; (old = *link) != NULL; link = &old->Next) {
        if (_wcsicmp(old->Interface, Interface) == 0) {
            if (_wcsicmp(old->Device, AV->Device) == 0)
                goto errorout;
            /* it was removed and connected again since the last scan */
            Ext2DeleteVolumePoints(old);
            *link = old->Next;
            delete old;
            break;
        }
    }

    known = GetVolumeNameForVolumeMountPointW(root, name, EXT2_NAME_LEN);
    if (!known && Ext2QueryDeviceLetter(AV->Device)) {
        /* Ext2Mgr has given it a letter with DefineDosDevice */
        goto errorout;
    }

    if (!Ext2QueryVolume(Interface, root, &EVP))
        goto errorout;

    if (!known) {

        /* the settings of the volume override the global one */
        if (!Ext2QueryVolumeSettings(EVP.UUID, &mount, &letter))
            mount = EVP.AutoMount;
        if (!mount)
            goto errorout;

        /* the letter saved with Ext2Mgr, otherwise the mount manager picks */
        if (letter && Ext2IsLetterFree(letter))
            Ext2CreateVolumeLetter(AV, letter);

        if (!Ext2AnnounceVolume(AV)) {
            rc = FALSE;
            goto errorout;
        }
    }

    /* remember it, to clean up when it is removed */
    AV->Next = g_amVolumes;
    g_amVolumes = AV;
    return TRUE;

errorout:

    delete AV;
    return rc;
}

static BOOL
Ext2AutoMountVolumes()
{
    PEXT2_AUTO_VOLUME AV, *link;
    WCHAR     *list = NULL, *p;
    ULONG      len = 0;
    CONFIGRET  cr;
    BOOL       rc = TRUE;
    LPGUID     guid = (LPGUID)&GUID_EXT2_HIDDEN_VOLUME;

    /* the list can grow between the two calls */
    do {
        delete [] list;
        list = NULL;
        cr = CM_Get_Device_Interface_List_SizeW(&len, guid, NULL,
                                    CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (cr != CR_SUCCESS || len == 0)
            return TRUE;
        list = new WCHAR[len];
        cr = CM_Get_Device_Interface_ListW(guid, NULL, list, len,
                                    CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    } while (cr == CR_BUFFER_SMALL);

    if (cr == CR_SUCCESS) {

        /* clean up first, a volume that was connected again should be able to
           get the same letter */
        link = &g_amVolumes;
        while ((AV = *link) != NULL) {
            for (p = list; *p; p += wcslen(p) + 1) {
                if (_wcsicmp(AV->Interface, p) == 0)
                    break;
            }
            if (*p) {
                link = &AV->Next;
            } else {
                Ext2DeleteVolumePoints(AV);
                *link = AV->Next;
                delete AV;
            }
        }

        for (p = list; *p; p += wcslen(p) + 1) {
            if (WaitForSingleObject(g_amStop, 0) == WAIT_OBJECT_0)
                break;
            if (!Ext2AutoMountVolume(p))
                rc = FALSE;
        }
    }

    delete [] list;
    return rc;
}

static unsigned __stdcall
Ext2AutoMountEngine(VOID *arg)
{
    HANDLE  events[2] = {g_amStop, g_amScan};
    DWORD   timeout = INFINITE;
    int     retries = 0;
    BOOL    done;

    /* no message box if a drive has no media */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);

    while (TRUE) {

        DWORD w = WaitForMultipleObjects(2, events, FALSE, timeout);
        if (w == WAIT_OBJECT_0 + 1) {
            if (WaitForSingleObject(g_amStop, EXT2_SETTLE_TIME) != WAIT_TIMEOUT)
                break;
            ResetEvent(g_amScan);
            retries = EXT2_RETRY_COUNT;
        } else if (w != WAIT_TIMEOUT) {
            break;
        }

        done = Ext2AutoMountVolumes();
        timeout = (!done && retries-- > 0) ? EXT2_RETRY_TIME : INFINITE;
    }

    return 0;
}

/* Ask for a scan of the volumes, doesn't wait for it */
VOID Ext2RequestAutoMount()
{
    if (g_amScan)
        SetEvent(g_amScan);
}

BOOL Ext2StartAutoMount()
{
    g_amScan = CreateEvent(NULL, FALSE, TRUE, NULL);
    g_amStop = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (g_amScan && g_amStop) {
        g_amThread = (HANDLE)_beginthreadex(NULL, 0, Ext2AutoMountEngine,
                                            NULL, 0, NULL);
    }

    return g_amThread != NULL;
}

VOID Ext2StopAutoMount()
{
    if (g_amThread) {
        SetEvent(g_amStop);
        WaitForSingleObject(g_amThread, 5000);
        CloseHandle(g_amThread);
        g_amThread = NULL;
    }
}
