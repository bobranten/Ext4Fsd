// CheckVolume.h : checks and repairs a volume with e2fsck.exe
//

#ifndef _CHECK_VOLUME_INCLUDE_
#define _CHECK_VOLUME_INCLUDE_

// sDevice is a NT path: "\??\X:" or "\Device\HarddiskVolume1"
void Ext2CheckVolume(CWnd *pParent, const CString &sDevice,
                     const CString &sTitle);

// "Ext2Mgr /check X:", used by the right-click menu of the Explorer
void Ext2CheckDrive(CHAR drvLetter);

#endif // _CHECK_VOLUME_INCLUDE_
