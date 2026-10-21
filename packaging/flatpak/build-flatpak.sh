#!/usr/bin/env bash
#
# Builds B.A.E. as a Flatpak, installs it for the current user, and writes a single-file
# bundle (BAE.flatpak) that can be installed on other machines.
#
#   bash packaging/flatpak/build-flatpak.sh <your GitHub username>
#
# The username only forms the app ID, io.github.<username>.BAE; nothing is uploaded.
# Works on SteamOS (Desktop Mode, in Konsole) and other Linux distributions with Flatpak:
# it uses the Flathub copy of flatpak-builder when the system doesn't have one.
#
# Options, as environment variables:
#   KDE_RUNTIME=6.10   use this KDE runtime branch instead of the newest Qt 6 one on Flathub

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="$ROOT/build-flatpak"

if [ $# -ne 1 ] || [ -z "$1" ]; then
	echo "Usage: bash packaging/flatpak/build-flatpak.sh <your GitHub username>" >&2
	exit 1
fi

# App ID rules: lower case, letters/digits/underscores, no leading digit (Flathub's conventions)
USERNAME_PART="$(printf '%s' "$1" | tr 'A-Z-' 'a-z_')"
if ! printf '%s' "$USERNAME_PART" | grep -Eq '^[a-z0-9_]+$'; then
	echo "\"$1\" doesn't look like a GitHub username (letters, digits and hyphens only)." >&2
	exit 1
fi
case "$USERNAME_PART" in [0-9]*) USERNAME_PART="_$USERNAME_PART" ;; esac
APP_ID="io.github.$USERNAME_PART.BAE"

if [ ! -f "$ROOT/lib/zlib/zlib.h" ] || [ ! -f "$ROOT/lib/lz4/lib/lz4.h" ]; then
	echo "lib/zlib or lib/lz4 is missing. From a git clone, run: git submodule update --init" >&2
	exit 1
fi

if ! command -v flatpak >/dev/null; then
	echo "Flatpak isn't installed. On most distributions it's in the package manager (e.g. flatpak)." >&2
	exit 1
fi

echo "App ID: $APP_ID"

# Flathub provides the KDE runtime and SDK (and flatpak-builder, if needed). Everything is
# installed per user, so Flathub must be a user remote even where the system already has it.
if ! flatpak remote-list --user --columns=name | grep -qx flathub; then
	flatpak remote-add --user flathub https://dl.flathub.org/repo/flathub.flatpakrepo
fi

# flatpak-builder: the system's, or Flathub's (SteamOS has no package manager for it)
if command -v flatpak-builder >/dev/null; then
	BUILDER=(flatpak-builder)
else
	if ! flatpak info --user org.flatpak.Builder >/dev/null 2>&1 && ! flatpak info --system org.flatpak.Builder >/dev/null 2>&1; then
		echo "Installing flatpak-builder from Flathub..."
		flatpak install --user -y --noninteractive flathub org.flatpak.Builder
	fi
	BUILDER=(flatpak run org.flatpak.Builder)
fi

# The newest Qt 6 KDE runtime on Flathub (older ones reach end of life)
if [ -z "${KDE_RUNTIME:-}" ]; then
	KDE_RUNTIME="$(flatpak remote-ls --user --runtime --columns=application,branch flathub \
		| awk '$1 == "org.kde.Sdk" { print $2 }' | grep -E '^6\.[0-9]+$' | sort -V | tail -n 1 || true)"
	if [ -z "$KDE_RUNTIME" ]; then
		echo "Couldn't find a Qt 6 KDE runtime on Flathub. Set one with KDE_RUNTIME=6.x" >&2
		exit 1
	fi
fi
echo "KDE runtime: $KDE_RUNTIME"

# Fill in the templates
mkdir -p "$WORK"
MANIFEST="$WORK/$APP_ID.yml"
sed -e "s|@APP_ID@|$APP_ID|g" -e "s|@RUNTIME_VERSION@|$KDE_RUNTIME|g" \
	"$ROOT/packaging/flatpak/bae.yml.in" > "$MANIFEST"
sed -e "s|@APP_ID@|$APP_ID|g" \
	"$ROOT/packaging/flatpak/bae.metainfo.xml.in" > "$WORK/$APP_ID.metainfo.xml"

# Build, install for this user, and export to a local repository.
# The first build downloads the KDE runtime and SDK (about 1-2 GB).
cd "$WORK"
"${BUILDER[@]}" --user --install --install-deps-from=flathub --force-clean \
	--state-dir="$WORK/.flatpak-builder" --repo="$WORK/repo" \
	"$WORK/build" "$MANIFEST"

# A single file that installs on other machines (it fetches the runtime from Flathub)
flatpak build-bundle --runtime-repo=https://dl.flathub.org/repo/flathub.flatpakrepo \
	"$WORK/repo" "$WORK/BAE.flatpak" "$APP_ID"

echo
echo "Installed $APP_ID: it's in the application menu, or run: flatpak run $APP_ID"
echo "Bundle for other machines: $WORK/BAE.flatpak"
echo "  install it there with:   flatpak install --user BAE.flatpak"
