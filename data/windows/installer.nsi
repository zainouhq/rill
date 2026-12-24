; The Windows download: installs Rill for the current user, without administrator rights.
;   makensis /DVERSION=1.2.3 /DSTAGE=FOLDER /DOUT=FILE [/DSIGN=COMMAND] installer.nsi
; STAGE is what cmake --install made. COMMAND signs the file whose path follows it.
;
; Rill goes into the folder app of $LOCALAPPDATA\Programs\Rill. The library, accounts and settings are elsewhere, and
; nothing here touches them. /S installs without a window and /D=FOLDER to another place. Everything the installer
; adds to Windows is named after the folder, so copies in differently named folders do not know each other.
; /PREPARE only unpacks, into the folder part beside the installer. Rill updates itself with that
; (src/app/update/WindowsInstaller.cpp).
; Exit code: 0 if installed, 2 if not.
Unicode true
!ifndef COMPRESSOR
    !define COMPRESSOR "/SOLID lzma"
!endif
SetCompressor ${COMPRESSOR}
!if "${COMPRESSOR}" == "/SOLID lzma"
    SetCompressorDictSize 64
!endif
!include MUI2.nsh
!include FileFunc.nsh
!include LogicLib.nsh

Name "Rill"
OutFile "${OUT}"
InstallDir "$LOCALAPPDATA\Programs\Rill"
RequestExecutionLevel user
AllowSkipFiles off
ManifestDPIAware true
BrandingText " "
VIProductVersion "${VERSION}.0"
VIAddVersionKey ProductName "Rill"
VIAddVersionKey ProductVersion "${VERSION}"
VIAddVersionKey FileDescription "Rill setup"
VIAddVersionKey FileVersion "${VERSION}"
VIAddVersionKey CompanyName "Zainou s. r. o."
VIAddVersionKey LegalCopyright "Copyright (c) 2026 Peter Baricic. MIT License."
!ifdef SIGN
    !finalize '${SIGN} "%1"' = 0
    !uninstfinalize '${SIGN} "%1"' = 0
!endif

!define MUI_ICON "${__FILEDIR__}\rill.ico"
!define MUI_UNICON "${__FILEDIR__}\rill.ico"
!define MUI_FINISHPAGE_TITLE "Rill is installed"
!define MUI_FINISHPAGE_TEXT "Find it in the Start menu. It updates itself."
!define MUI_FINISHPAGE_RUN "$INSTDIR\app\bin\rill.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Open Rill"
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!define MUI_UNCONFIRMPAGE_TEXT_TOP "This removes Rill. Your library, accounts and settings stay."
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE English

!define APPS "Software\Microsoft\Windows\CurrentVersion\Uninstall"
Var Prepare
Var Folder       ; its name without the path
Var Target       ; where the files go

!macro StopWith MESSAGE
    SetErrorLevel 2
    MessageBox MB_OK|MB_ICONSTOP "${MESSAGE}" /SD IDOK
    Abort "${MESSAGE}"
!macroend

Function .onInit
    StrCpy $Prepare 0
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/PREPARE" $1
    ${IfNot} ${Errors}
        StrCpy $Prepare 1
        StrCpy $INSTDIR "$EXEDIR\part"
    ${EndIf}
    ${GetFileName} "$INSTDIR" $Folder
FunctionEnd

Section
    ${If} $Prepare = 1
        StrCpy $Target "$INSTDIR"
    ${Else}
        ; Never someone else's folder: updating and uninstalling delete folders in it.
        ${IfNot} ${FileExists} "$INSTDIR\uninstall-rill.exe"
        ${AndIf} ${FileExists} "$INSTDIR\*.*"
            ${DirState} "$INSTDIR" $0
            ${If} $0 <> 0
                !insertmacro StopWith "$INSTDIR contains something other than Rill."
            ${EndIf}
        ${EndIf}
        ; First, so that an installation that is cut off can be repeated and removed.
        SetOutPath "$INSTDIR"
        WriteUninstaller "$INSTDIR\uninstall-rill.exe"
        ; Not into new yet: Rill takes that for a complete version when it quits.
        RMDir /r "$INSTDIR\setup"
        StrCpy $Target "$INSTDIR\setup"
    ${EndIf}

    SetOutPath "$Target"
    ClearErrors
    File /r "${STAGE}\*"
    WriteUninstaller "$Target\uninstall-rill.exe"      ; rill-swap puts it in place, so that updates bring theirs
    ${If} ${Errors}
        SetOutPath "$TEMP"
        RMDir /r "$INSTDIR\setup"
        !insertmacro StopWith "Windows could not write all files of Rill."
    ${EndIf}
    ${If} $Prepare = 1
        SetErrorLevel 0
        Return
    ${EndIf}

    ; The folder in use could not be renamed.
    SetOutPath "$INSTDIR"
    InitPluginsDir
    CopyFiles /SILENT "$INSTDIR\setup\bin\rill-swap.exe" "$PLUGINSDIR\rill-swap.exe"
    retry:
    StrCpy $0 1
    ExecWait '"$PLUGINSDIR\rill-swap.exe" 0 "$INSTDIR" setup ${VERSION}' $0
    ${If} $0 = 3
        MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Rill is open. Close its windows, then choose Retry." /SD IDCANCEL IDRETRY retry
    ${EndIf}
    ${If} $0 <> 0
        RMDir /r "$INSTDIR\setup"
        ${IfNot} ${FileExists} "$INSTDIR\app\bin\rill.exe"
            Delete "$INSTDIR\uninstall-rill.exe"
        ${EndIf}
        !insertmacro StopWith "Rill was not installed. A file in $INSTDIR may be in use."
    ${EndIf}

    CreateShortcut "$SMPROGRAMS\$Folder.lnk" "$INSTDIR\app\bin\rill.exe"
    WriteRegStr HKCU "${APPS}\$Folder" "DisplayName" "$Folder"
    WriteRegStr HKCU "${APPS}\$Folder" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${APPS}\$Folder" "DisplayIcon" "$INSTDIR\app\bin\rill.exe"
    WriteRegStr HKCU "${APPS}\$Folder" "Publisher" "Zainou s. r. o."
    WriteRegStr HKCU "${APPS}\$Folder" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${APPS}\$Folder" "UninstallString" '"$INSTDIR\uninstall-rill.exe"'
    WriteRegStr HKCU "${APPS}\$Folder" "QuietUninstallString" '"$INSTDIR\uninstall-rill.exe" /S'
    WriteRegDWORD HKCU "${APPS}\$Folder" "NoModify" 1
    WriteRegDWORD HKCU "${APPS}\$Folder" "NoRepair" 1
    ${GetSize} "$INSTDIR\app" "/S=0K" $0 $1 $2
    WriteRegDWORD HKCU "${APPS}\$Folder" "EstimatedSize" $0
    SetErrorLevel 0
SectionEnd

Function un.onInit
    ; The copy that each version brings is in app, one folder further down.
    ${If} ${FileExists} "$INSTDIR\bin\rill.exe"
        ${GetParent} "$INSTDIR" $INSTDIR
    ${EndIf}
FunctionEnd

!macro StopIfRunning PROGRAM
    ${If} ${FileExists} "${PROGRAM}"
        FileOpen $0 "${PROGRAM}" a
        IfErrors open
        FileClose $0
    ${EndIf}
!macroend

Section Uninstall
    ${GetFileName} "$INSTDIR" $Folder
    SetOutPath "$TEMP"
    ; Windows does not open a program for writing while it runs, and does not rename a folder with open files.
    ; Then nothing has been deleted yet.
    RMDir /r "$INSTDIR\old"
    retry:
    ClearErrors
    !insertmacro StopIfRunning "$INSTDIR\update\rill-swap.exe"
    !insertmacro StopIfRunning "$INSTDIR\app\bin\rill.exe"
    !insertmacro StopIfRunning "$INSTDIR\app\bin\QtWebEngineProcess.exe"
    ${If} ${FileExists} "$INSTDIR\app\*.*"
        Rename "$INSTDIR\app" "$INSTDIR\old"
        ${If} ${Errors}
            open:
            MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Rill is open. Close its windows, then choose Retry." /SD IDCANCEL IDRETRY retry
            SetErrorLevel 2
            Abort "Rill was not removed."
        ${EndIf}
    ${EndIf}
    RMDir /r "$INSTDIR\old"
    RMDir /r "$INSTDIR\new"
    RMDir /r "$INSTDIR\setup"
    RMDir /r "$INSTDIR\update"
    Delete "$SMPROGRAMS\$Folder.lnk"
    DeleteRegKey HKCU "${APPS}\$Folder"
    Delete "$INSTDIR\uninstall-rill.exe"
    RMDir "$INSTDIR"
SectionEnd
