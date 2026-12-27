// CheckVolume.cpp : checks and repairs a volume with e2fsck.exe
//

#include "stdafx.h"
#include "ext2mgr.h"
#include "CheckVolume.h"

#ifdef _DEBUG
#define new DEBUG_NEW
#undef THIS_FILE
static char THIS_FILE[] = __FILE__;
#endif

#define SUPERBLOCK_READ     4096
#define SUPERBLOCK_MAGIC    1080

/*
 * A volume that was formatted again can still have old backups of an ext
 * superblock, and e2fsck would use these to "repair" it and destroy the new
 * filesystem. So only volumes that have the superblock in the normal place are
 * accepted, like in chkdsk (see Ext2Fmt\uext.c).
 */
static DWORD Ext2FindSuperblock(LPCTSTR Device, PBOOL Found)
{
    HANDLE  Handle;
    PUCHAR  Buffer;
    DWORD   Bytes = 0, rc = ERROR_SUCCESS;

    *Found = FALSE;

    Buffer = (PUCHAR)VirtualAlloc(NULL, SUPERBLOCK_READ, MEM_COMMIT,
                                  PAGE_READWRITE);
    if (!Buffer) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    Handle = CreateFile(Device, GENERIC_READ,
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

void Ext2CheckVolume(CWnd *pParent, const CString &sDevice,
                     const CString &sTitle)
{
    STARTUPINFO         Startup = {0};
    PROCESS_INFORMATION Process = {0};
    CHAR                System[MAX_PATH] = {0};
    CString             text, device, command;
    HWND                hWnd = pParent ? pParent->GetSafeHwnd() : NULL;
    BOOL                found;
    DWORD               error;
    int                 rc;

    if (!GetSystemDirectory(System, MAX_PATH)) {
        return;
    }

    text = CString(System) + "\\e2fsck.exe";
    if (GetFileAttributes(text) == INVALID_FILE_ATTRIBUTES) {
        text = "The program " + text + " is not installed.";
        MessageBox(hWnd, text, "Ext2 Volume Manager", MB_OK | MB_ICONSTOP);
        return;
    }

    /* "\??\X:" or "\Device\HarddiskVolume1" */
    if (sDevice.Left(4) == "\\??\\") {
        device = "\\\\.\\" + sDevice.Mid(4);
    } else {
        device = "\\\\.\\GLOBALROOT" + sDevice;
    }

    error = Ext2FindSuperblock(device, &found);
    if (error) {
        text.Format("%s\n\nThe volume could not be read, error %u.",
                    (LPCTSTR)sTitle, error);
        MessageBox(hWnd, text, "Check volume", MB_OK | MB_ICONSTOP);
        return;
    }
    if (!found) {
        text = sTitle + "\n\n"
               "No ext2, ext3 or ext4 filesystem was found. If there was one "
               "and its superblock is damaged, use e2fsck.exe in a command "
               "prompt.";
        MessageBox(hWnd, text, "Check volume", MB_OK | MB_ICONSTOP);
        return;
    }

    text = sTitle + "\n\n"
           "Do you want to repair the errors that are found?\n\n"
           "Yes:\tcheck and repair the volume. Close all files on it first.\n"
           "No:\tonly check the volume, nothing is changed.\n\n"
           "If the disk itself is failing, copy your files before you repair "
           "the volume.";
    rc = MessageBox(hWnd, text, "Check volume",
                    MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2);
    if (rc != IDYES && rc != IDNO) {
        return;
    }

    command.Format("\"%s\\cmd.exe\" /c \"\"%s\\e2fsck.exe\" -f %s \"%s\" & "
                   "echo. & pause\"", System, System,
                   rc == IDYES ? "-y" : "-n", (LPCTSTR)device);

    Startup.cb = sizeof(Startup);
    Startup.lpTitle = (LPSTR)"Check volume";
    if (!CreateProcess(CString(System) + "\\cmd.exe", command.GetBuffer(0),
                       NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL,
                       &Startup, &Process)) {
        command.ReleaseBuffer();
        MessageBox(hWnd, "The check could not be started.",
                   "Ext2 Volume Manager", MB_OK | MB_ICONSTOP);
        return;
    }
    command.ReleaseBuffer();
    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);
}

void Ext2CheckDrive(CHAR drvLetter)
{
    CString device, title;

    device.Format("\\??\\%c:", toupper(drvLetter));
    title.Format("Drive %c:", toupper(drvLetter));
    Ext2CheckVolume(NULL, device, title);
}
