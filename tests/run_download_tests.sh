#!/usr/bin/env bash
set -euo pipefail

SERVER_BIN="./server"
TEST_BIN="./test_download"
PORT=2121
PASSWORD="secret_test_pass"
USE_VALGRIND="${1:-0}"

if [[ ! -x "$SERVER_BIN" ]]; then
    echo "[ERREUR] Binaire serveur introuvable ou non executable : $SERVER_BIN" >&2
    exit 1
fi

TMP_BASE="$(mktemp -d /tmp/ftp_dl_test.XXXXXX)"
SRV_ROOT="$TMP_BASE/root"
CLI_TMP="$TMP_BASE/client"
SRV_PID=""

cleanup() {
    if [[ -n "$SRV_PID" ]] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill -TERM "$SRV_PID" 2>/dev/null || true
        wait "$SRV_PID" 2>/dev/null || true
    fi
    rm -rf "$TMP_BASE"
}
trap cleanup EXIT

mkdir -p "$SRV_ROOT/sous_dossier" "$CLI_TMP"

: > "$TMP_BASE/fichier_hors_racine"

: > "$SRV_ROOT/file_0.bin"
printf 'A' > "$SRV_ROOT/file_1.bin"
dd if=/dev/urandom of="$SRV_ROOT/file_16384.bin" bs=16384 count=1 status=none
dd if=/dev/urandom of="$SRV_ROOT/file_40000.bin" bs=40000 count=1 status=none
dd if=/dev/urandom of="$SRV_ROOT/file_3mb.bin" bs=1M count=3 status=none

if [[ "$USE_VALGRIND" == "--valgrind" ]]; then
    valgrind --leak-check=full --show-leak-kinds=all --track-fds=yes \
        --error-exitcode=42 \
        "$SERVER_BIN" -P "$PORT" -r "$SRV_ROOT" -p "$PASSWORD" &
else
    "$SERVER_BIN" -P "$PORT" -r "$SRV_ROOT" -p "$PASSWORD" &
fi
SRV_PID=$!

for _ in $(seq 1 50); do
    if bash -c "echo > /dev/tcp/127.0.0.1/$PORT" 2>/dev/null; then
        break
    fi
    sleep 0.1
done

"$TEST_BIN" 127.0.0.1 "$PORT" "$PASSWORD" "$SRV_ROOT" "$CLI_TMP"

for f in file_0.bin file_1.bin file_16384.bin file_40000.bin file_3mb.bin; do
    orig_hash="$(sha256sum "$SRV_ROOT/$f" | awk '{print $1}')"
    dl_hash="$(sha256sum "$CLI_TMP/dl_$f" | awk '{print $1}')"
    if [[ "$orig_hash" != "$dl_hash" ]]; then
        echo "[ECHEC] Empreinte SHA-256 différente pour $f"
        exit 1
    fi
done

kill -TERM "$SRV_PID"
wait "$SRV_PID"
SRV_PID=""

echo "[OK] Suite complète validée avec succès."