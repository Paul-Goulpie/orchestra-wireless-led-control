#!/bin/sh
# screenshots.sh — regenerate the UI screenshots of the documentation
#
# Runs the demo server (simulated gateway and host) on a temporary port with
# a throwaway password, seeds the configuration history, then drives headless
# Chrome over the DevTools protocol (tools/screenshots.mjs).
# Needs: a built binary (make), google-chrome, node >= 20; pngquant optional.
# Usage: tools/screenshots.sh [output-dir]   (default: ../docs/images/web)
set -eu
WEB=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(cd "${1:-$WEB/../docs/images/web}" 2>/dev/null && pwd || { mkdir -p "$1" && cd "$1" && pwd; })
PORT=${PORT:-8097}
TMP=$(mktemp -d)
"$WEB/build/orchgateway-web" -demo -listen 127.0.0.1:$PORT -settings "$TMP/settings.json" >"$TMP/server.log" 2>&1 &
SERVER=$!
trap 'kill $SERVER 2>/dev/null; rm -rf "$TMP"' EXIT
sleep 1

URL=http://127.0.0.1:$PORT
head -c 12 /dev/urandom | base64 | tr -d '/+=' > "$TMP/pw"
J='Content-Type: application/json'
curl -sf -H "$J" -d "{\"password\":\"$(cat "$TMP/pw")\"}" $URL/api/setup >/dev/null
C="curl -sf -b $TMP/cj -c $TMP/cj -H Content-Type:application/json"
$C -d "{\"password\":\"$(cat "$TMP/pw")\"}" $URL/api/login >/dev/null

# Two configuration changes, so that the history has something to compare
for step in a b; do
    $C $URL/api/config | STEP=$step python3 -c '
import json, os, sys
c = json.loads(json.load(sys.stdin)["text"])
if os.environ["STEP"] == "a":
    c["nodes"][3]["name"] = "violin_04"; c["network"]["refresh_interval_ms"] = 500
else:
    c["nodes"][4]["name"] = "cello_05"
print(json.dumps({"text": json.dumps(c, indent=2)}))' > "$TMP/cfg.json"
    $C -d @"$TMP/cfg.json" $URL/api/config/apply >/dev/null
    sleep 1.5
done

mkdir -p "$TMP/shots"
node --experimental-websocket --no-warnings "$WEB/tools/screenshots.mjs" $URL "$TMP/pw" "$TMP/shots"
# Lossy palette compression (~3x smaller, no visible change) when available
if command -v pngquant >/dev/null; then
    pngquant --force --skip-if-larger --strip --quality 80-95 --ext .png "$TMP/shots"/*.png || true
else
    echo "pngquant not found: screenshots left uncompressed" >&2
fi
cp "$TMP/shots"/*.png "$OUT/"
echo "Screenshots written to $OUT"
