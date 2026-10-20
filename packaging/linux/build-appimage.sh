#!/usr/bin/env bash
#
# Builds BAE-x86_64.AppImage: one file with Qt bundled, which runs on SteamOS and
# other x86-64 Linux distributions (Debian 12+, Ubuntu 22.04+, Fedora 36+, Arch...).
#
# Run it on Ubuntu 22.04, which sets the oldest systems the AppImage will run on
# (Linux programs only run where the C library is the same version or newer):
#   - a Ubuntu 22.04 PC or VM:  bash packaging/linux/build-appimage.sh
#   - Windows, using WSL:       wsl --install -d Ubuntu-22.04   (then run the line above inside it)
#   - Docker, on any OS:        docker run --rm -v "$PWD":/src -w /src ubuntu:22.04 bash packaging/linux/build-appimage.sh
#
# The AppImage is written to build-appimage/BAE-x86_64.AppImage.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="$ROOT/build-appimage"
QMAKE=/usr/lib/qt5/bin/qmake

if [ "$(uname -m)" != "x86_64" ]; then
	echo "This script builds the x86-64 AppImage and must run on x86-64." >&2
	exit 1
fi

if [ ! -f "$ROOT/lib/zlib/zlib.h" ] || [ ! -f "$ROOT/lib/lz4/lib/lz4.h" ]; then
	echo "lib/zlib or lib/lz4 is missing. From a git clone, run: git submodule update --init" >&2
	exit 1
fi

. /etc/os-release
if [ "${ID:-}" != "ubuntu" ] || [ "${VERSION_ID:-}" != "22.04" ]; then
	echo "Note: this is ${PRETTY_NAME:-an unknown system}, not Ubuntu 22.04."
	echo "      The AppImage will only run on systems at least as new as this one."
fi

# Build tools and Qt 5 (sudo is only needed when not running as root, e.g. outside Docker)
SUDO=""
[ "$(id -u)" -eq 0 ] || SUDO="sudo"
$SUDO apt-get update
if ! apt-cache show qtbase5-dev >/dev/null 2>&1; then
	echo "Qt 5 isn't available. It's in Ubuntu's \"universe\" section; enable it with:" >&2
	echo "  sudo apt-get install -y software-properties-common && sudo add-apt-repository -y universe" >&2
	exit 1
fi
DEBIAN_FRONTEND=noninteractive $SUDO apt-get install -y --no-install-recommends \
	build-essential qtbase5-dev qtbase5-dev-tools qt5-qmake \
	ca-certificates wget file

mkdir -p "$WORK"
cd "$WORK"

# Compile, then install into the AppImage's folder layout (AppDir/usr/...)
"$QMAKE" "$ROOT/BAE.pro" PREFIX=/usr CONFIG+=release
make -j"$(nproc)"
rm -rf AppDir
make install INSTALL_ROOT="$WORK/AppDir"

# Inside an AppImage the menu entry must name the program, not a path
sed -i -e 's|^Exec=.*|Exec=bae %F|' -e '/^TryExec=/d' AppDir/usr/share/applications/bae.desktop

# Qt 5 runs through XWayland, which every Wayland desktop provides. Without this, a session
# that sets QT_QPA_PLATFORM=wayland would ask for a Wayland plugin the AppImage doesn't include.
mkdir -p AppDir/apprun-hooks
cat > AppDir/apprun-hooks/bae-qt-platform.sh <<'EOF'
case "${QT_QPA_PLATFORM:-}" in
	""|*wayland*) export QT_QPA_PLATFORM=xcb ;;
esac
EOF

# linuxdeploy copies Qt and the other libraries BAE needs into AppDir, then packs the AppImage.
# The runtime is the small program at the start of every AppImage that mounts and starts it.
mkdir -p tools
for tool in linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage \
            linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage \
            AppImage/type2-runtime/releases/download/continuous/runtime-x86_64; do
	file="tools/$(basename "$tool")"
	[ -s "$file" ] || wget -q -O "$file" "https://github.com/$tool"
	chmod +x "$file"
done

# Run the tools without FUSE, which WSL and Docker usually don't have
export APPIMAGE_EXTRACT_AND_RUN=1
export QMAKE
export LDAI_RUNTIME_FILE="$WORK/tools/runtime-x86_64"
export OUTPUT=BAE-x86_64.AppImage
rm -f "$OUTPUT"
PATH="$WORK/tools:$PATH" tools/linuxdeploy-x86_64.AppImage \
	--appdir AppDir \
	--plugin qt \
	--desktop-file AppDir/usr/share/applications/bae.desktop \
	--icon-file AppDir/usr/share/icons/hicolor/256x256/apps/bae.png \
	--output appimage

echo
echo "Done: $WORK/$OUTPUT"
