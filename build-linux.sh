#!/usr/bin/env bash
# Horton Cam – OBS plugin fordítása és telepítése Linuxon (Ubuntu 24.04 / 26.04, OBS a hivatalos PPA-ból)
#
#   ./build-linux.sh          függőségek + fordítás + telepítés a saját felhasználónak
#   ./build-linux.sh --test   előtte a magkönyvtár tesztjei is lefutnak
#
# Telepítés helye: ~/.config/obs-studio/plugins/horton-cam (rendszergazda jog nem kell hozzá).
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
LOG="$PWD/build_linux_log.txt"
: > "$LOG"

hiba() {
	echo
	echo "HIBA tortent. Kuldd el Claude-nak a build_linux_log.txt-t (itt van: $LOG)."
	exit 1
}
trap hiba ERR

if [ "$(id -u)" -eq 0 ]; then
	echo "Ne rootkent (es ne sudo-val) futtasd: a plugin annak a felhasznalonak telepul, aki futtatja,"
	echo "es az OBS a sajat felhasznalod mappajaban keresi. A csomagokhoz a script maga ker sudo jelszot."
	exit 1
fi
if pgrep -x obs >/dev/null 2>&1; then
	echo "Zard be az OBS-t, majd futtasd ujra."
	exit 1
fi
if ! command -v obs >/dev/null 2>&1; then
	echo "Nincs telepitve az OBS. Elobb:"
	echo "  sudo add-apt-repository ppa:obsproject/obs-studio && sudo apt update && sudo apt install obs-studio"
	exit 1
fi

if [ ! -f core/CMakeLists.txt ]; then
	if [ -d .git ] && command -v git >/dev/null 2>&1; then
		echo "A mag (core) submodule letoltese..."
		git submodule update --init core
	fi
	[ -f core/CMakeLists.txt ] || { echo "Hianyzik a mag (core): git clone --recursive kell, vagy a teljes forras-csomag."; exit 1; }
fi

echo "1/4 Forditashoz szukseges csomagok (sudo jelszot kerhet)..."
sudo apt-get install -y build-essential cmake ninja-build pkg-config git \
	libavcodec-dev libavutil-dev libjansson-dev libavahi-client-dev libsimde-dev >>"$LOG" 2>&1

if [ "${1:-}" = "--test" ]; then
	echo "    A magkonyvtar tesztjei (kb. 1 perc)..."
	cmake -S core -B build_core_tests -G Ninja -DHC_CORE_TESTS=ON -DHC_CORE_DECODER=OFF >>"$LOG" 2>&1
	cmake --build build_core_tests >>"$LOG" 2>&1
	ctest --test-dir build_core_tests --output-on-failure >>"$LOG" 2>&1
	echo "    Tesztek: rendben."
fi

echo "2/4 Beallitas (OBS $(obs --version 2>/dev/null | head -1))..."
cmake --preset ubuntu-x86_64 --fresh >>"$LOG" 2>&1

echo "3/4 Forditas (nehany perc)..."
cmake --build --preset ubuntu-x86_64 >>"$LOG" 2>&1

echo "4/4 Telepites..."
SO="$(find build_x86_64 -maxdepth 2 -name 'horton-cam.so' | head -1)"
[ -n "$SO" ] || { echo "Nem keszult el a horton-cam.so" >>"$LOG"; false; }
DEST="$HOME/.config/obs-studio/plugins/horton-cam"
rm -rf "$DEST"
mkdir -p "$DEST/bin/64bit" "$DEST/data"
install -m 0755 "$SO" "$DEST/bin/64bit/horton-cam.so"
cp -r data/. "$DEST/data/"
echo
echo "KESZ. Telepitve ide: $DEST"
echo "Inditsd el az OBS-t; a naplo: Sugo -> Naplofajlok -> Aktualis naplofajl megtekintese."
