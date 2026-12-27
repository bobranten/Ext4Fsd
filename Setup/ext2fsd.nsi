; ext2fsd.nsi
;
; This is a NSIS script to create an install program for the Ext2Fsd project
; developed by Bo Brantén <bosse@accum.se> in 2020 to help beta testing.
;
; To build an installation program follow these steps:
; 1. Install NSIS (Nullsoft Scriptable Install System)
; 2. Compile Ext2Mgr, Ext2Srv, uext and Ext4Fsd, and build e2fsck.exe with
;    Ext2Fsck/build.sh.
; 3. Run the command "makensis ext2fsd.nsi"
; This will create an install program called "Ext2Fsd-setup.exe".
; (for compatibility reasons the install program, install direcory and
;  file names are still called Ext2Fsd even if the driver supports the
;  ext2, ext3 and ext4 filesystems)
;
Unicode true
Name "Ext2,Ext3,Ext4 filesystem driver"
!define PROJECTNAME "Ext2Fsd"
!define DRIVERNAME "Ext2Fsd"
Icon "..\Ext2Mgr\res\Ext2Mgr.ico"
Caption "${PROJECTNAME} 0.71"
DirText "This is a release of the ${PROJECTNAME} project from Bo Brantén to test the new ext4 features metadata checksums and 64-bit block numbers. You may choose the install directory:"
InstallDir "$PROGRAMFILES\${PROJECTNAME}"
OutFile "${PROJECTNAME}-setup.exe"

; the paths to the binaries when compiled with Visual Studio to support Windows 10.
; (the driver files are automatically signed or testsigned by Visual Studio)
!define MGRPATH_X86 "..\Ext2Mgr\Release\x86"
!define MGRPATH_X64 "..\Ext2Mgr\Release\x64"
!define SRVPATH_X86 "..\Ext2Srv\Release\x86"
!define SRVPATH_X64 "..\Ext2Srv\Release\x64"
!define FMTPATH_X86 "..\Ext2Fmt\Release\x86"
!define FMTPATH_X64 "..\Ext2Fmt\Release\x64"
!define FCKPATH_X86 "..\Ext2Fsck\Release\x86"
!define FCKPATH_X64 "..\Ext2Fsck\Release\x64"
!define SYSPATH_X86 "..\drivers\Release\x86"
!define SYSPATH_X64 "..\drivers\Release\x64"
!define MSVPATH_X86 "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC\14.42.34433\x86\Microsoft.VC143.CRT"
!define MSVPATH_X64 "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC\14.42.34433\x64\Microsoft.VC143.CRT"
!define MFCPATH_X86 "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC\14.42.34433\x86\Microsoft.VC143.MFC"
!define MFCPATH_X64 "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Redist\MSVC\14.42.34433\x64\Microsoft.VC143.MFC"
!define VCDLL_X86 "vcruntime140"
!define VCDLL_X64A "vcruntime140"
!define VCDLL_X64B "vcruntime140_1"
!define MFCDLL "mfc140"

; the paths to the binaries when compiled with an older WDK to support Windows XP - Windows 8.1.
; (remember to sign or testsign the driver files before packing the installation program)
;!define MGRPATH_X86 "..\..\Ext2Fsd-0.69\Setup"
;!define MGRPATH_X64 "..\..\Ext2Fsd-0.69\Setup"
;!define SRVPATH_X86 "..\..\Ext2Fsd-0.69\Setup"
;!define SRVPATH_X64 "..\..\Ext2Fsd-0.69\Setup"
;!define SYSPATH_X86 "..\Ext4Fsd\winxp\fre\i386"
;!define SYSPATH_X64 "..\Ext4Fsd\winnet\fre\amd64"
;!define MSVPATH_X86 "c:\windows\syswow64"
;!define MSVPATH_X64 "c:\windows\syswow64" ; "c:\windows\sysnative"
;!define MFCPATH_X86 "c:\windows\syswow64"
;!define MFCPATH_X64 "c:\windows\syswow64" ; "c:\windows\sysnative"
;!define VCDLL_X86 "msvcrt"
;!define VCDLL_X64 "msvcrt"
;!define MFCDLL "mfc42"
; note that when building the installation program on a 64-bit system
; the 32-bit system dll's will be in the "\windows\syswow64" directory while
; the 64-bit system dll's will be in the "\windows\system32" directory and
; since the installation script compiler itself is a 32-process the
; "\windows\system32" directory is reached through the alias "\windows\sysnative"
; (in this case the app's and dll's is always 32-bit so we get
;  the dll's from the "\windows\syswow64" directory)

RequestExecutionLevel admin

; chkdsk.exe loads uraw.dll for all volumes that Windows doesn't know, so other
; programs can install a file with this name too. It is only ours if it is
; identical to the uext4.dll that was installed together with it.
; input: $0 = the system directory, output: $1 = 1 if uraw.dll is ours, else 0
!macro IS_URAW_OURS un
Function ${un}IsUrawOurs
    StrCpy $1 0
    ClearErrors
    FileOpen $2 "$0\uraw.dll" r
    IfErrors done
    FileOpen $3 "$0\uext4.dll" r
    IfErrors close
    next:
        ; both are empty at the end of the files
        FileReadByte $2 $4
        FileReadByte $3 $5
        StrCmp $4 $5 0 differ
        StrCmp $4 "" 0 next
    StrCpy $1 1
    differ:
    FileClose $3
    close:
    FileClose $2
    done:
FunctionEnd
!macroend
!insertmacro IS_URAW_OURS ""
!insertmacro IS_URAW_OURS "un."

Function .onInit
    SetShellVarContext all
    IfFileExists $WINDIR\SysWOW64\*.* 0 else
        ; 64-bit
        StrCpy $INSTDIR "$PROGRAMFILES64\${PROJECTNAME}"
        Goto endif
    else:
        ; 32-bit
        StrCpy $INSTDIR "$PROGRAMFILES\${PROJECTNAME}"
    endif:
FunctionEnd

Section "Driver"
SetShellVarContext all
ReadRegStr $0 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PROJECTNAME}" \
                   "UninstallString"
StrCmp $0 "" install
    ; uninstall an old version if any.
install:

SetOutPath $INSTDIR

; select the files.
IfFileExists $WINDIR\SysWOW64\*.* 0 else
    ; 64-bit.
    File "${MSVPATH_X64}\${VCDLL_X64A}.dll"
    File "${MSVPATH_X64}\${VCDLL_X64B}.dll"
    File "${MFCPATH_X64}\${MFCDLL}.dll"
    File "${MGRPATH_X64}\Ext2Mgr.exe"
    File "${SRVPATH_X64}\Ext2Srv.exe"
;    File "${SYSPATH_X64}\${DRIVERNAME}.pdb"
    File "${SYSPATH_X64}\${DRIVERNAME}.sys"
    ; the library for format.com and chkdsk.exe, "format X: /fs:ext4" and
    ; "chkdsk X:" load these. chkdsk uses uraw.dll and needs e2fsck.exe.
    ; a uraw.dll from another program is kept, this must be checked before
    ; uext4.dll is replaced.
    StrCpy $0 "$WINDIR\sysnative"
    Call IsUrawOurs
    SetOutPath "$WINDIR\sysnative"
    File /oname=uext2.dll "${FMTPATH_X64}\uext.dll"
    File /oname=uext3.dll "${FMTPATH_X64}\uext.dll"
    File /oname=uext4.dll "${FMTPATH_X64}\uext.dll"
    StrCmp $1 1 +2
    IfFileExists "$WINDIR\sysnative\uraw.dll" +2
    File /oname=uraw.dll "${FMTPATH_X64}\uext.dll"
    File "${FCKPATH_X64}\e2fsck.exe"
    SetOutPath $INSTDIR
    Goto endif
else:
    ; 32-bit.
    File "${MSVPATH_X86}\${VCDLL_X86}.dll"
    File "${MFCPATH_X86}\${MFCDLL}.dll"
    File "${MGRPATH_X86}\Ext2Mgr.exe"
    File "${SRVPATH_X86}\Ext2Srv.exe"
;    File "${SYSPATH_X86}\${DRIVERNAME}.pdb"
    File "${SYSPATH_X86}\${DRIVERNAME}.sys"
    ; the library for format.com and chkdsk.exe, "format X: /fs:ext4" and
    ; "chkdsk X:" load these. chkdsk uses uraw.dll and needs e2fsck.exe.
    ; a uraw.dll from another program is kept, this must be checked before
    ; uext4.dll is replaced.
    StrCpy $0 "$SYSDIR"
    Call IsUrawOurs
    SetOutPath "$SYSDIR"
    File /oname=uext2.dll "${FMTPATH_X86}\uext.dll"
    File /oname=uext3.dll "${FMTPATH_X86}\uext.dll"
    File /oname=uext4.dll "${FMTPATH_X86}\uext.dll"
    StrCmp $1 1 +2
    IfFileExists "$SYSDIR\uraw.dll" +2
    File /oname=uraw.dll "${FMTPATH_X86}\uext.dll"
    File "${FCKPATH_X86}\e2fsck.exe"
    SetOutPath $INSTDIR
endif:

File "..\ext4fsd\${DRIVERNAME}.inf"

SetOutPath $INSTDIR\Documents
File "..\ext4fsd\COPYRIGHT.txt"
File "..\ext4fsd\FAQ.txt"
File "..\ext4fsd\notes.txt"
File "..\ext4fsd\readme.txt"

; install the driver.
IfFileExists $WINDIR\SysWOW64\*.* 0 else32
    ; 64-bit
    ; the install program is a 32-bit process so the 64-bit version of rundll32 is found in the sysnative directory.
    ExecWait '"$WINDIR\sysnative\rundll32.exe" setupapi.dll,InstallHinfSection DefaultInstall 132 $INSTDIR\${DRIVERNAME}.inf'
    Goto endif32
else32:
    ; 32-bit
    ExecWait '"rundll32.exe" setupapi.dll,InstallHinfSection DefaultInstall 132 $INSTDIR\${DRIVERNAME}.inf'
endif32:

; add an entry to the right-click menu of the drives in the Explorer.
WriteRegStr HKLM "Software\Classes\Drive\shell\Ext2Fsd.Check" "" "Check and repair (ext2, ext3, ext4)..."
WriteRegStr HKLM "Software\Classes\Drive\shell\Ext2Fsd.Check" "Icon" "$INSTDIR\Ext2Mgr.exe"
WriteRegStr HKLM "Software\Classes\Drive\shell\Ext2Fsd.Check\command" "" '"$INSTDIR\Ext2Mgr.exe" /check %1'

; create the uninstaller.
WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PROJECTNAME}" \
            "DisplayName" "Ext2,Ext3,Ext4 filesystem driver"
WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PROJECTNAME}" \
            "UninstallString" '"$INSTDIR\Uninstall.exe"'
WriteUninstaller "Uninstall.exe"

; create the start menu items.
createDirectory "$SMPROGRAMS\${PROJECTNAME}"
createShortCut "$SMPROGRAMS\${PROJECTNAME}\Ext2 Volume Manager.lnk" "$INSTDIR\Ext2Mgr.exe" "" "$INSTDIR\Ext2Mgr.exe" "" SW_SHOWNORMAL "" "Ext2 Volume Manager"
createShortCut "$SMPROGRAMS\${PROJECTNAME}\Uninstall Ext2Fsd.lnk" "$INSTDIR\Uninstall.exe" "" "$INSTDIR\Uninstall.exe" "" SW_SHOWNORMAL "" "Uninstall Ext2Fsd"
createDirectory "$SMPROGRAMS\${PROJECTNAME}\Documents"
createShortCut "$SMPROGRAMS\${PROJECTNAME}\Documents\COPYRIGHT.lnk" "$INSTDIR\Documents\COPYRIGHT.txt" "" "" "" SW_SHOWNORMAL "" "COPYRIGHT"
createShortCut "$SMPROGRAMS\${PROJECTNAME}\Documents\FAQ.lnk" "$INSTDIR\Documents\FAQ.txt" "" "" "" SW_SHOWNORMAL "" "FAQ"
createShortCut "$SMPROGRAMS\${PROJECTNAME}\Documents\Release notes.lnk" "$INSTDIR\Documents\notes.txt" "" "" "" SW_SHOWNORMAL "" "Release notes"
createShortCut "$SMPROGRAMS\${PROJECTNAME}\Documents\README.lnk" "$INSTDIR\Documents\readme.txt" "" "" "" SW_SHOWNORMAL "" "README"

; install Ext2Srv and start the driver.
ExecWait '"$INSTDIR\Ext2Srv.exe" /installasservice'
ExecWait '"net.exe" start ${DRIVERNAME}'
SectionEnd

Function un.onInit
    SetShellVarContext all

    MessageBox MB_YESNO "This will uninstall ${PROJECTNAME}. Continue?" IDYES continue
        Abort
    continue:

    IfFileExists $WINDIR\SysWOW64\*.* 0 else
        ; 64-bit
        StrCpy $INSTDIR "$PROGRAMFILES64\${PROJECTNAME}"
        Goto endif
    else:
        ; 32-bit
        StrCpy $INSTDIR "$PROGRAMFILES\${PROJECTNAME}"
    endif:
FunctionEnd

Section "Uninstall"
SetShellVarContext all

; stop and uninstall Ext2Srv.
ExecWait '"net.exe" stop ext2srv'
ExecWait '"$INSTDIR\Ext2Srv.exe" /removeservice'

; uninstall the driver.
IfFileExists $WINDIR\SysWOW64\*.* 0 else
    ; 64-bit
    ExecWait '"$WINDIR\sysnative\rundll32.exe" setupapi.dll,InstallHinfSection DefaultUninstall 132 $INSTDIR\${DRIVERNAME}.inf'
    Delete $INSTDIR\${VCDLL_X64A}.dll"
    Delete $INSTDIR\${VCDLL_X64B}.dll"
    StrCpy $0 "$WINDIR\sysnative"
    Call un.IsUrawOurs
    StrCmp $1 1 0 +2
    Delete "$WINDIR\sysnative\uraw.dll"
    Delete "$WINDIR\sysnative\uext2.dll"
    Delete "$WINDIR\sysnative\uext3.dll"
    Delete "$WINDIR\sysnative\uext4.dll"
    Delete "$WINDIR\sysnative\e2fsck.exe"
    Goto endif
else:
    ; 32-bit
    ExecWait '"rundll32.exe" setupapi.dll,InstallHinfSection DefaultUninstall 132 $INSTDIR\${DRIVERNAME}.inf'
    Delete $INSTDIR\${VCDLL_X86}.dll"
    StrCpy $0 "$SYSDIR"
    Call un.IsUrawOurs
    StrCmp $1 1 0 +2
    Delete "$SYSDIR\uraw.dll"
    Delete "$SYSDIR\uext2.dll"
    Delete "$SYSDIR\uext3.dll"
    Delete "$SYSDIR\uext4.dll"
    Delete "$SYSDIR\e2fsck.exe"
endif:

; delete the start menu items.
Delete "$SMPROGRAMS\${PROJECTNAME}\Documents\COPYRIGHT.lnk"
Delete "$SMPROGRAMS\${PROJECTNAME}\Documents\FAQ.lnk"
Delete "$SMPROGRAMS\${PROJECTNAME}\Documents\Release notes.lnk"
Delete "$SMPROGRAMS\${PROJECTNAME}\Documents\README.lnk"
Delete "$SMPROGRAMS\${PROJECTNAME}\Ext2 Volume Manager.lnk"
Delete "$SMPROGRAMS\${PROJECTNAME}\Uninstall Ext2Fsd.lnk"
RMDir "$SMPROGRAMS\${PROJECTNAME}\Documents"
RMDir "$SMPROGRAMS\${PROJECTNAME}"

; delete the installed files.
Delete $INSTDIR\Documents\COPYRIGHT.txt"
Delete $INSTDIR\Documents\FAQ.txt"
Delete $INSTDIR\Documents\notes.txt"
Delete $INSTDIR\Documents\readme.txt"

Delete $INSTDIR\${DRIVERNAME}.inf
;Delete $INSTDIR\${DRIVERNAME}.pdb
Delete $INSTDIR\${DRIVERNAME}.sys
Delete $INSTDIR\${MFCDLL}.dll"
Delete $INSTDIR\Ext2Mgr.exe"
Delete $INSTDIR\Ext2Srv.exe"
Delete $INSTDIR\Uninstall.exe

RMDir $INSTDIR\Documents
RMDir $INSTDIR

; delete the entry in the right-click menu.
DeleteRegKey HKLM "Software\Classes\Drive\shell\Ext2Fsd.Check"

; delete the reg key for the uninstaller.
DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PROJECTNAME}"
SectionEnd
