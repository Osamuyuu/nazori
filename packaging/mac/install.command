#!/bin/bash
# Nazori installer for macOS: copies the plug-ins into your user plug-in folders (no admin password needed).
cd "$(dirname "$0")" || exit 1
VST3_DIR="$HOME/Library/Audio/Plug-Ins/VST3"
AU_DIR="$HOME/Library/Audio/Plug-Ins/Components"

if [ ! -d "Nazori.vst3" ] || [ ! -d "Nazori.component" ]; then
    echo "[FAIL] Nazori.vst3 / Nazori.component not found next to this script."
    read -n 1 -s -r -p "Press any key to close"; echo
    exit 1
fi

mkdir -p "$VST3_DIR" "$AU_DIR"
rm -rf "$VST3_DIR/Nazori.vst3" "$AU_DIR/Nazori.component"
cp -R "Nazori.vst3" "$VST3_DIR/" && cp -R "Nazori.component" "$AU_DIR/"

# Files downloaded from the internet are quarantined by macOS (the plug-ins are not notarized).
xattr -dr com.apple.quarantine "$VST3_DIR/Nazori.vst3" "$AU_DIR/Nazori.component" 2>/dev/null
# Let macOS re-read the list of Audio Units.
killall -9 AudioComponentRegistrar 2>/dev/null

if [ -d "$VST3_DIR/Nazori.vst3" ] && [ -d "$AU_DIR/Nazori.component" ]; then
    echo "[OK] Installed:"
    echo "  $VST3_DIR/Nazori.vst3"
    echo "  $AU_DIR/Nazori.component"
    echo "Restart Studio One / Logic. Look for Nazori (vendor: Osamuyuu); in Studio One add it to the events as an Event FX."
else
    echo "[FAIL] Copy failed."
fi
read -n 1 -s -r -p "Press any key to close"; echo
