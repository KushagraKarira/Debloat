#!/usr/bin/env bash
set -euo pipefail

# Packages a self-contained macOS .app bundle inside a single drag-and-drop .dmg.
# Requires Homebrew packages: gtk4 libadwaita pkg-config librsvg dylibbundler

VERSION="${1:-2.0.0}"
ARCH="$(uname -m)"
APP_NAME="Android Debloater"
APP_DIR="${APP_NAME}.app"
DMG_NAME="debloater-${VERSION}-macos-${ARCH}.dmg"
BREW_PREFIX="$(brew --prefix)"

rm -rf "$APP_DIR" dist-mac "$DMG_NAME"
mkdir -p "$APP_DIR/Contents/MacOS" \
         "$APP_DIR/Contents/Frameworks" \
         "$APP_DIR/Contents/Resources/share/glib-2.0/schemas" \
         "$APP_DIR/Contents/Resources/etc/gtk-4.0"

cp debloater "$APP_DIR/Contents/MacOS/debloater-bin"
cp packages.ini "$APP_DIR/Contents/Resources/packages.ini"

# Info.plist
cat > "$APP_DIR/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key>
  <string>debloater</string>
  <key>CFBundleIdentifier</key>
  <string>com.KushagraKarira.Debloat</string>
  <key>CFBundleName</key>
  <string>Android Debloater</string>
  <key>CFBundleDisplayName</key>
  <string>Android Debloater</string>
  <key>CFBundlePackageType</key>
  <string>APPL</string>
  <key>CFBundleShortVersionString</key>
  <string>${VERSION}</string>
  <key>CFBundleVersion</key>
  <string>${VERSION}</string>
  <key>CFBundleIconFile</key>
  <string>AppIcon</string>
  <key>NSHighResolutionCapable</key>
  <true/>
  <key>LSMinimumSystemVersion</key>
  <string>12.0</string>
  <key>NSHumanReadableCopyright</key>
  <string>GPL-3.0 2019-2026 Kushagra Karira</string>
</dict>
</plist>
EOF

# Generate .icns icon from ProjectLogo.svg
if command -v rsvg-convert >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
    ICONSET="dist-mac/AppIcon.iconset"
    mkdir -p "$ICONSET"
    for sz in 16 32 128 256 512; do
        rsvg-convert -w "$sz" -h "$sz" ProjectLogo.svg -o "$ICONSET/icon_${sz}x${sz}.png"
        sz2=$((sz * 2))
        rsvg-convert -w "$sz2" -h "$sz2" ProjectLogo.svg -o "$ICONSET/icon_${sz}x${sz}@2x.png"
    done
    iconutil -c icns "$ICONSET" -o "$APP_DIR/Contents/Resources/AppIcon.icns" || true
fi

# Bundle dynamic libraries cleanly with dylibbundler
if command -v dylibbundler >/dev/null 2>&1; then
    dylibbundler -od -b \
        -x "$APP_DIR/Contents/MacOS/debloater-bin" \
        -d "$APP_DIR/Contents/Frameworks/" \
        -p "@executable_path/../Frameworks/" \
        -s "$BREW_PREFIX/lib"
fi

# Bundle GLib schemas
if [ -d "$BREW_PREFIX/share/glib-2.0/schemas" ]; then
    cp -f "$BREW_PREFIX/share/glib-2.0/schemas/"*.xml "$APP_DIR/Contents/Resources/share/glib-2.0/schemas/" 2>/dev/null || true
    glib-compile-schemas "$APP_DIR/Contents/Resources/share/glib-2.0/schemas"
fi

# Bundle Adwaita icon theme
if [ -d "$BREW_PREFIX/share/icons/Adwaita" ]; then
    mkdir -p "$APP_DIR/Contents/Resources/share/icons/Adwaita"
    cp -f "$BREW_PREFIX/share/icons/Adwaita/index.theme" "$APP_DIR/Contents/Resources/share/icons/Adwaita/" 2>/dev/null || true
    for sub in symbolic 16x16 24x24 32x32 48x48 scalable; do
        if [ -d "$BREW_PREFIX/share/icons/Adwaita/$sub" ]; then
            cp -r "$BREW_PREFIX/share/icons/Adwaita/$sub" "$APP_DIR/Contents/Resources/share/icons/Adwaita/"
        fi
    done
fi

# Default GTK4 settings
cat > "$APP_DIR/Contents/Resources/etc/gtk-4.0/settings.ini" <<'EOF'
[Settings]
gtk-icon-theme-name=Adwaita
EOF

# Launcher script pointing GTK4/GLib at bundled resources (also works in CLI mode)
cat > "$APP_DIR/Contents/MacOS/debloater" <<'EOF'
#!/usr/bin/env bash
BUNDLE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
export XDG_DATA_DIRS="$BUNDLE_DIR/Resources/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
export GSETTINGS_SCHEMA_DIR="$BUNDLE_DIR/Resources/share/glib-2.0/schemas"
export GTK_DATA_PREFIX="$BUNDLE_DIR/Resources"
export GTK_EXE_PREFIX="$BUNDLE_DIR/Resources"
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
exec "$BUNDLE_DIR/MacOS/debloater-bin" "$@"
EOF
chmod +x "$APP_DIR/Contents/MacOS/debloater"

# Ad-hoc code sign (required on Apple Silicon arm64)
if command -v codesign >/dev/null 2>&1; then
    codesign --force --deep --sign - "$APP_DIR"
fi

# Create drag-and-drop .dmg
DMG_STAGE="dist-mac/dmg"
mkdir -p "$DMG_STAGE"
cp -R "$APP_DIR" "$DMG_STAGE/"
ln -s /Applications "$DMG_STAGE/Applications"
hdiutil create -volname "$APP_NAME" -srcfolder "$DMG_STAGE" -ov -format UDZO "$DMG_NAME"
echo "Created $DMG_NAME"
