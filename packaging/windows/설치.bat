@echo off
setlocal
rem Nazori VST3 installer: copies the Nazori.vst3 folder next to this file into C:\Program Files\Common Files\VST3
set "SRC=%~dp0Nazori.vst3"
set "DST=%CommonProgramW6432%\VST3\Nazori.vst3"
set "DLL=Contents\x86_64-win\Nazori.vst3"
rem the elevation below gets this file's path from the environment, not pasted into the PowerShell command
rem (a ' in the path would end the PowerShell string there)
set "NAZORI_SELF=%~f0"
rem set while the outcome depends on a copy that was started with administrator rights
set "ASKED="

rem xcopy passes over files whose path has 260 characters or more, without an error, and the installed version would be
rem gone by then. The longest path inside Nazori.vst3 (moduleinfo.json) adds 35.
if not "%SRC:~224,1%"=="" (
    echo [FAIL] The path of this folder is too long to copy from. Nothing was installed.
    echo        Move this folder to a simple place such as C:\Nazori and run it again.
    goto :end
)
if not exist "%SRC%\%DLL%" (
    echo [FAIL] Nazori.vst3 folder not found next to this file.
    goto :end
)

rem "/elevated" marks the copy of this script that was started with administrator rights below: it goes
rem straight to the copying. It never asks again, so a PC where the check cannot succeed gets one prompt, not a chain.
if /i "%~1"=="/elevated" goto :copy

rem Administrator already? fltmc only runs with administrator rights.
fltmc >nul 2>&1
if not errorlevel 1 goto :copy

rem Windows starts a .bat as administrator with the command line cmd /C "path". cmd takes those quotes off again if the path
rem has no blank or has one of its special characters, and from some folders the copy with administrator rights then never
rem starts, without a word: with & or ^ anywhere in the path, with ( , ; = if it has no blank, with @ if it has one.
for /f "tokens=1* delims=&^" %%a in ("%NAZORI_SELF%") do if not "%%b"=="" goto :badpath
for /f "tokens=1* delims= " %%a in ("%NAZORI_SELF%") do if "%%b"=="" (set "BAD=(,;=") else (set "BAD=@")
for /f "tokens=1* delims=%BAD%" %%a in ("%NAZORI_SELF%") do if not "%%b"=="" goto :badpath

echo Asking for administrator permission - click "Yes" in the Windows prompt...
set "ASKED=1"
powershell -NoProfile -Command "try { Start-Process -FilePath $env:NAZORI_SELF -ArgumentList '/elevated' -Verb RunAs -Wait -ErrorAction Stop } catch { Write-Host ('  reason: ' + $_.Exception.Message); exit 1 }"
if errorlevel 1 (
    echo [FAIL] Administrator permission was not granted. Nothing was installed.
    goto :end
)
goto :verify

:badpath
echo [FAIL] Windows cannot start this file as administrator from this folder. Nothing was installed.
echo        One of these characters in the path is in the way: ^& ^^ ^( , ; = @
echo        "%NAZORI_SELF%"
echo        Move this folder to a simple place such as C:\Nazori and run it again.
goto :end

:copy
rem What is installed now is the Nazori.vst3 folder or, from another way of installing, one file of that name.
rem A program that has Nazori loaded keeps the plug-in file locked. Find that out before anything is deleted:
rem otherwise the rest of the installed folder (moduleinfo.json) is replaced around a plug-in file that stays.
set "OLD=%DST%\%DLL%"
if exist "%DST%" if not exist "%DST%\" set "OLD=%DST%"
if exist "%OLD%" (
    rem a file copied by hand can be read-only: it could not be opened below either, and is not in use
    attrib -r "%OLD%" >nul 2>&1
    2>nul ( >>"%OLD%" (call ) ) || goto :copied
)
if exist "%DST%\" (rmdir /s /q "%DST%" >nul 2>&1) else (if exist "%DST%" del /f /q "%DST%" >nul 2>&1)
xcopy "%SRC%" "%DST%\" /e /i /q /y >nul 2>&1
:copied
if /i "%~1"=="/elevated" exit /b

:verify
rem The installed plug-in file must be this version's, byte for byte. A program that still has Nazori loaded
rem keeps the old file locked: then it cannot be replaced and the old one is still there.
if exist "%DST%\%DLL%" goto :compare
rem no plug-in file in place: one file named Nazori.vst3 that could not be removed, or nothing was copied
if exist "%DST%" if not exist "%DST%\" goto :inuse
echo [FAIL] Not found after install: %DST%
echo        Move this folder to a simple place such as C:\Nazori and run it again.
goto :end
:compare
fc /b "%SRC%\%DLL%" "%DST%\%DLL%" >nul 2>&1
if not errorlevel 1 goto :ok
:inuse
echo [FAIL] The installed Nazori could not be replaced - it is in use.
echo        Close Studio One and any other program that has Nazori loaded, then run this again.
if defined ASKED echo        If no program has Nazori open: Windows may not have started the administrator step from this folder.
if defined ASKED echo        Move this folder to a simple place such as C:\Nazori and run it again.
goto :end
:ok
echo [OK] Installed: %DST%
echo Start or restart Studio One. Look for Nazori ^(vendor: Osamuyuu^) and add it to the events
echo as an Event FX ^(not as a channel insert^).
:end
if /i not "%~1"=="/nopause" pause
