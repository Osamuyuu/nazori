#!/bin/bash
# Nazori for macOS: download the latest release and install it for the current user (no admin password).
#   curl -fsSL https://raw.githubusercontent.com/Osamuyuu/nazori/main/install-mac.sh | bash
# Files downloaded with curl are not quarantined by macOS, so Gatekeeper does not block the plug-ins.
set -e
URL="https://github.com/Osamuyuu/nazori/releases/latest/download/Nazori-mac.zip"
VST3_DIR="$HOME/Library/Audio/Plug-Ins/VST3"
AU_DIR="$HOME/Library/Audio/Plug-Ins/Components"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo "Downloading Nazori..."
curl -fsSL "$URL" -o "$TMP/Nazori-mac.zip"
ditto -x -k "$TMP/Nazori-mac.zip" "$TMP"

mkdir -p "$VST3_DIR" "$AU_DIR"
rm -rf "$VST3_DIR/Nazori.vst3" "$AU_DIR/Nazori.component"
cp -R "$TMP/Nazori-mac/Nazori.vst3" "$VST3_DIR/"
cp -R "$TMP/Nazori-mac/Nazori.component" "$AU_DIR/"
xattr -dr com.apple.quarantine "$VST3_DIR/Nazori.vst3" "$AU_DIR/Nazori.component" 2>/dev/null || true
killall -9 AudioComponentRegistrar 2>/dev/null || true

echo "[OK] Nazori installed:"
echo "  $VST3_DIR/Nazori.vst3"
echo "  $AU_DIR/Nazori.component"
for f in /Library/Audio/Plug-Ins/VST3/Nazori.vst3 /Library/Audio/Plug-Ins/Components/Nazori.component; do
    if [ -e "$f" ]; then
        echo "Note: an older copy is also in $f - remove it with:  sudo rm -rf \"$f\""
    fi
done
echo "Restart Studio One."
