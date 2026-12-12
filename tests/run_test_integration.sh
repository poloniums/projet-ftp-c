#!/usr/bin/env bash
set -euo pipefail

PORT=2121
PASSWORD="secret"
TMP_BASE=$(mktemp -d /tmp/ftp_integ_test.XXXXXX)
ROOT_DIR="$TMP_BASE/root"
SRV_PID=""

cleanup() {
    if [ -n "$SRV_PID" ] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill -INT "$SRV_PID" 2>/dev/null || true
        wait "$SRV_PID" 2>/dev/null || true
    fi
    rm -rf "$TMP_BASE"
}
trap cleanup EXIT

mkdir -p "$ROOT_DIR/sous_dossier"
echo "bonjour ftp" > "$ROOT_DIR/test.txt"

./server -p "$PASSWORD" -P "$PORT" -r "$ROOT_DIR" &
SRV_PID=$!
sleep 0.2

./test_server_client

echo "=== TEST INTEGRATION CLIENT/SERVEUR REUSSI ==="
