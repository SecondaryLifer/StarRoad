#!/usr/bin/env bash
# Serve StarRoad.cia on the LAN and print a QR code for FBI
# (Remote Install -> Scan QR Code). Only the .cia is exposed: it is copied
# into a directory of its own, so the repo (and user/smrpg.sfc) stay private.
#
#   tools/serve_cia.sh [port]      default port 8642, Ctrl-C to stop
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
port="${1:-8642}"
cia="$root/StarRoad.cia"
dir="$root/.cache/serve-cia"

[[ -f "$cia" ]] || { echo "no $cia - run make first" >&2; exit 1; }
ip="$(ip route get 1.1.1.1 | grep -oP 'src \K\S+')"

mkdir -p "$dir"
cp -f "$cia" "$dir/StarRoad.cia"
url="http://$ip:$port/StarRoad.cia"

qrencode -o "$dir/qr.png" -s 10 -m 4 "$url"
qrencode -t ANSIUTF8 -m 2 "$url"
echo "$url"
echo "QR image: $dir/qr.png"
echo "FBI: Remote Install -> Scan QR Code. Ctrl-C here when it's installed."

exec python3 -m http.server "$port" --bind "$ip" --directory "$dir"
