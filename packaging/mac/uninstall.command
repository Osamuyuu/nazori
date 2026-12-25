#!/bin/bash
# Nazori uninstaller for macOS
VST3="$HOME/Library/Audio/Plug-Ins/VST3/Nazori.vst3"
AU="$HOME/Library/Audio/Plug-Ins/Components/Nazori.component"
rm -rf "$VST3" "$AU"
killall -9 AudioComponentRegistrar 2>/dev/null
if [ -e "$VST3" ] || [ -e "$AU" ]; then
    echo "[FAIL] Could not remove all files."
else
    echo "[OK] Removed Nazori (VST3 and AU)."
fi
read -n 1 -s -r -p "Press any key to close"; echo
