@echo off
setlocal
rem Nazori VST3 uninstaller
set "DST=%CommonProgramW6432%\VST3\Nazori.vst3"
if not exist "%DST%" (
    echo Not installed: %DST%
    goto :end
)

rem "/elevated" marks the copy of this script that was started with administrator rights below (it never asks again)
if /i "%~1"=="/elevated" goto :remove

rem Administrator already? fltmc only runs with administrator rights.
fltmc >nul 2>&1
if not errorlevel 1 goto :remove

echo Asking for administrator permission - click "Yes" in the Windows prompt...
powershell -NoProfile -Command "try { Start-Process -FilePath '%~f0' -ArgumentList '/elevated' -Verb RunAs -Wait -ErrorAction Stop } catch { Write-Host ('  reason: ' + $_.Exception.Message); exit 1 }"
if errorlevel 1 (
    echo [FAIL] Administrator permission was not granted. Nothing was removed.
    goto :end
)
goto :verify

:remove
rem The Nazori.vst3 folder or, from another way of installing, one file of that name. A program that has Nazori
rem loaded keeps the plug-in file locked: then nothing is removed (not the rest of the folder around it either).
set "OLD=%DST%\Contents\x86_64-win\Nazori.vst3"
if not exist "%DST%\" set "OLD=%DST%"
if exist "%OLD%" (
    rem a file copied by hand can be read-only: it could not be opened below either, and is not in use
    attrib -r "%OLD%" >nul 2>&1
    2>nul ( >>"%OLD%" (call ) ) || goto :removed
)
if exist "%DST%\" (rmdir /s /q "%DST%" >nul 2>&1) else (del /f /q "%DST%" >nul 2>&1)
:removed
if /i "%~1"=="/elevated" exit /b

:verify
if exist "%DST%" (
    echo [FAIL] Could not remove %DST%
    echo        Close Studio One and any other program that has Nazori loaded, then run this again.
) else (
    echo [OK] Removed %DST%
)
:end
if /i not "%~1"=="/nopause" pause
