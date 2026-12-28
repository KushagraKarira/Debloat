#!/usr/bin/env bash
set -euo pipefail

# Packages a self-contained portable Windows x86_64 bundle (no MSYS2 required).
# Must be run inside an MSYS2 UCRT64 shell after `make`.

VERSION="${1:-2.0.0}"
PKG_NAME="debloater-${VERSION}-windows-x86_64"
STAGE="dist-win/${PKG_NAME}"
MINGW_PREFIX="${MINGW_PREFIX:-/ucrt64}"

rm -rf dist-win
mkdir -p "$STAGE" \
         "$STAGE/etc/gtk-4.0" \
         "$STAGE/share/glib-2.0/schemas" \
         "$STAGE/share/icons/hicolor/scalable/apps" \
         "$STAGE/lib/gdk-pixbuf-2.0/2.10.0/loaders"

cp debloater.exe debloater-cli.exe "$STAGE/"
cp packages.ini README.md LICENSE "$STAGE/"
cp ProjectLogo.svg "$STAGE/share/icons/hicolor/scalable/apps/com.KushagraKarira.Debloat.svg"

# Optional gdbus helper for GApplication D-Bus/single-instance support on Windows
if [ -f "$MINGW_PREFIX/bin/gdbus.exe" ]; then
    cp "$MINGW_PREFIX/bin/gdbus.exe" "$STAGE/"
fi

# Bundle all non-system DLL dependencies referenced by our executables and pixbuf loaders
copy_deps() {
    local bin="$1"
    ldd "$bin" 2>/dev/null \
        | awk -v prefix="${MINGW_PREFIX}/bin/" 'index(tolower($3), tolower(prefix)) == 1 { print $3 }' \
        | while read -r dll; do
            if [ -f "$dll" ] && [ ! -f "$STAGE/$(basename "$dll")" ]; then
                cp "$dll" "$STAGE/"
            fi
        done
}

copy_deps debloater.exe
copy_deps debloater-cli.exe

# Copy gdk-pixbuf loaders (SVG, PNG, etc.) and generate portable loaders.cache
if [ -d "$MINGW_PREFIX/lib/gdk-pixbuf-2.0/2.10.0/loaders" ]; then
    cp -f "$MINGW_PREFIX/lib/gdk-pixbuf-2.0/2.10.0/loaders/"*.dll "$STAGE/lib/gdk-pixbuf-2.0/2.10.0/loaders/" 2>/dev/null || true
    for loader in "$STAGE/lib/gdk-pixbuf-2.0/2.10.0/loaders/"*.dll; do
        [ -f "$loader" ] && copy_deps "$loader"
    done
    if command -v gdk-pixbuf-query-loaders >/dev/null 2>&1; then
        MINGW_WIN_PREFIX="$(cygpath -m "$MINGW_PREFIX" 2>/dev/null || echo "$MINGW_PREFIX")"
        gdk-pixbuf-query-loaders \
            | sed 's|\\|/|g' \
            | sed "s|${MINGW_WIN_PREFIX}/||gI" \
            | sed "s|${MINGW_PREFIX}/||gI" \
            > "$STAGE/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache" || true
    fi
fi

# Do a second dependency pass to catch transitive DLLs pulled in by the first pass
for dll in "$STAGE/"*.dll; do
    [ -f "$dll" ] && copy_deps "$dll"
done

# Bundle GLib schemas and compile them
if [ -d "$MINGW_PREFIX/share/glib-2.0/schemas" ]; then
    cp -f "$MINGW_PREFIX/share/glib-2.0/schemas/"*.xml "$STAGE/share/glib-2.0/schemas/" 2>/dev/null || true
    glib-compile-schemas "$STAGE/share/glib-2.0/schemas"
fi

# Bundle Adwaita icons (symbolic + core sizes) so UI icons render cleanly
if [ -d "$MINGW_PREFIX/share/icons/Adwaita" ]; then
    mkdir -p "$STAGE/share/icons/Adwaita"
    cp -f "$MINGW_PREFIX/share/icons/Adwaita/index.theme" "$STAGE/share/icons/Adwaita/" 2>/dev/null || true
    for sub in symbolic 16x16 24x24 32x32 48x48 scalable; do
        if [ -d "$MINGW_PREFIX/share/icons/Adwaita/$sub" ]; then
            cp -r "$MINGW_PREFIX/share/icons/Adwaita/$sub" "$STAGE/share/icons/Adwaita/"
        fi
    done
fi
if [ -f "$MINGW_PREFIX/share/icons/hicolor/index.theme" ]; then
    cp -f "$MINGW_PREFIX/share/icons/hicolor/index.theme" "$STAGE/share/icons/hicolor/"
fi

# Default GTK4 settings
cat > "$STAGE/etc/gtk-4.0/settings.ini" <<'EOF'
[Settings]
gtk-icon-theme-name=Adwaita
EOF

# Short Windows quick-start note inside bundle
cat > "$STAGE/WINDOWS-README.txt" <<'EOF'
Android Debloater for Windows (Portable x86_64)
===============================================
- Run `debloater.exe` for the graphical app (GUI).
- Run `debloater-cli.exe --help` in PowerShell/CMD for terminal mode.

Prerequisite:
- Install Android Platform Tools (`adb.exe`) and ensure it is in your PATH,
  OR drop `adb.exe` (+ its companion DLLs: AdbWinApi.dll, AdbWinUsbApi.dll)
  directly into this folder beside `debloater.exe`.
EOF

# Create portable zip archive
(
    cd dist-win
    if command -v zip >/dev/null 2>&1; then
        zip -rq "../${PKG_NAME}.zip" "$PKG_NAME"
    else
        powershell.exe -NoProfile -Command "Compress-Archive -Path '${PKG_NAME}' -DestinationPath '../${PKG_NAME}.zip' -Force"
    fi
)
echo "Created ${PKG_NAME}.zip"

# Build a single-file installer exe with Inno Setup if ISCC.exe is installed
ISCC=""
if [ -f "/c/Program Files (x86)/Inno Setup 6/ISCC.exe" ]; then
    ISCC="/c/Program Files (x86)/Inno Setup 6/ISCC.exe"
elif command -v iscc >/dev/null 2>&1; then
    ISCC="$(command -v iscc)"
fi

if [ -n "$ISCC" ]; then
    MSYS2_ARG_CONV_EXCL='*' "$ISCC" \
        "/DMyAppVersion=${VERSION}" \
        "/DStageDir=$(cygpath -w "$(pwd)/$STAGE")" \
        "/DOutDir=$(cygpath -w "$(pwd)")" \
        "$(cygpath -w "$(pwd)/packaging/windows/installer.iss")"
    echo "Created debloater-${VERSION}-windows-x86_64-setup.exe"
else
    echo "Note: Inno Setup (ISCC.exe) not found; skipped single-file installer .exe."
fi
