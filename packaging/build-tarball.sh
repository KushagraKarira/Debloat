#!/usr/bin/env bash
set -euo pipefail

VERSION="${1:-2.0.0}"
ARCH="${2:-$(uname -m)}"
PKG_NAME="debloater-${VERSION}-linux-${ARCH}"
STAGE_DIR="$(mktemp -d)"

trap 'rm -rf "$STAGE_DIR"' EXIT

mkdir -p "$STAGE_DIR/$PKG_NAME"
cp debloater "$STAGE_DIR/$PKG_NAME/"
cp packages.ini README.md LICENSE "$STAGE_DIR/$PKG_NAME/"
cp ProjectLogo.svg "$STAGE_DIR/$PKG_NAME/com.KushagraKarira.Debloat.svg"
cp data/com.KushagraKarira.Debloat.desktop "$STAGE_DIR/$PKG_NAME/"
cp data/com.KushagraKarira.Debloat.metainfo.xml "$STAGE_DIR/$PKG_NAME/"

cat > "$STAGE_DIR/$PKG_NAME/install.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
PREFIX="${PREFIX:-$HOME/.local}"
mkdir -p "$PREFIX/bin" "$PREFIX/share/debloater" \
         "$PREFIX/share/applications" "$PREFIX/share/metainfo" \
         "$PREFIX/share/icons/hicolor/scalable/apps"
install -m755 debloater "$PREFIX/bin/debloater"
install -m644 packages.ini "$PREFIX/share/debloater/packages.ini"
install -m644 com.KushagraKarira.Debloat.desktop "$PREFIX/share/applications/"
install -m644 com.KushagraKarira.Debloat.metainfo.xml "$PREFIX/share/metainfo/"
install -m644 com.KushagraKarira.Debloat.svg "$PREFIX/share/icons/hicolor/scalable/apps/"
echo "Installed Android Debloater to $PREFIX (ensure $PREFIX/bin is in your PATH)."
EOF
chmod +x "$STAGE_DIR/$PKG_NAME/install.sh"

tar -C "$STAGE_DIR" -czf "${PKG_NAME}.tar.gz" "$PKG_NAME"
echo "Created ${PKG_NAME}.tar.gz"
