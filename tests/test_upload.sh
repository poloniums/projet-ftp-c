#!/usr/bin/env bash
set -euo pipefail

USE_VALGRIND=0
if [[ "${1:-}" == "--valgrind" ]]; then
    USE_VALGRIND=1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

SERVER_BIN="${PROJECT_ROOT}/bin/server"
TEST_BIN="${PROJECT_ROOT}/bin/test_upload"

# Si les binaires sont à la racine plutôt que dans bin/, s'adapter automatiquement
if [[ ! -x "${SERVER_BIN}" && -x "${PROJECT_ROOT}/server" ]]; then
    SERVER_BIN="${PROJECT_ROOT}/server"
fi
if [[ ! -x "${TEST_BIN}" && -x "${PROJECT_ROOT}/test_upload" ]]; then
    TEST_BIN="${PROJECT_ROOT}/test_upload"
fi

if [[ ! -x "${SERVER_BIN}" || ! -x "${TEST_BIN}" ]]; then
    echo "Compilation des binaires..."
    make -C "${PROJECT_ROOT}" STRICT=1 server test_upload
    if [[ -x "${PROJECT_ROOT}/bin/server" ]]; then
        SERVER_BIN="${PROJECT_ROOT}/bin/server"
        TEST_BIN="${PROJECT_ROOT}/bin/test_upload"
    else
        SERVER_BIN="${PROJECT_ROOT}/server"
        TEST_BIN="${PROJECT_ROOT}/test_upload"
    fi
fi

WORK_DIR="$(mktemp -d /tmp/ftp_test_upload.XXXXXX)"
ROOT_DIR="${WORK_DIR}/root"
CLIENT_TMP="${WORK_DIR}/client"
SERVER_LOG="${WORK_DIR}/server.log"
VALGRIND_LOG="${WORK_DIR}/valgrind.log"
mkdir -p "${ROOT_DIR}" "${CLIENT_TMP}"

SERVER_PID=""

cleanup() {
    if [[ -n "${SERVER_PID}" ]] && kill -0 "${SERVER_PID}" 2>/dev/null; then
        kill -TERM "${SERVER_PID}" 2>/dev/null || true
        wait "${SERVER_PID}" 2>/dev/null || true
    fi
    rm -rf "${WORK_DIR}"
}
trap cleanup EXIT

# Sélection d'un port libre éphémère
PORT=2121
PASSWORD="secret_test_upload_2026"

if [[ "${USE_VALGRIND}" -eq 1 ]]; then
    valgrind --leak-check=full --show-leak-kinds=all --track-fds=yes \
             --error-exitcode=99 --log-file="${VALGRIND_LOG}" \
             "${SERVER_BIN}" -p "${PASSWORD}" -P "${PORT}" -r "${ROOT_DIR}" \
             >"${SERVER_LOG}" 2>&1 &
else
    "${SERVER_BIN}" -p "${PASSWORD}" -P "${PORT}" -r "${ROOT_DIR}" \
        >"${SERVER_LOG}" 2>&1 &
fi
SERVER_PID=$!

# Attente active que le port TCP soit ouvert
READY=0
for _ in $(seq 1 50); do
    if ! kill -0 "${SERVER_PID}" 2>/dev/null; then
        echo "[ECHEC] Le serveur s'est arrete prematurement :"
        cat "${SERVER_LOG}"
        exit 1
    fi
    if python3 -c "import socket; s=socket.create_connection(('127.0.0.1', ${PORT}), 0.1); s.close()" 2>/dev/null; then
        READY=1
        break
    fi
    sleep 0.1
done

if [[ "${READY}" -ne 1 ]]; then
    echo "[ECHEC] Le serveur n'ecoute pas sur le port ${PORT}."
    cat "${SERVER_LOG}" || true
    exit 1
fi

# Exécution de la suite de tests C
set +e
"${TEST_BIN}" "127.0.0.1" "${PORT}" "${PASSWORD}" "${ROOT_DIR}" "${CLIENT_TMP}"
TEST_RC=$?
set -e

# Vérification SHA-256 indépendante côté shell sur les fichiers uploadés
SHA_OK=1
check_sha() {
    local src="$1"
    local dst="$2"
    local h1 h2
    h1="$(sha256sum "${src}" | awk '{print $1}')"
    h2="$(sha256sum "${dst}" | awk '{print $1}')"
    if [[ "${h1}" != "${h2}" ]]; then
        echo "[ECHEC] SHA-256 different pour ${dst} (${h1} != ${h2})"
        SHA_OK=0
    fi
}

check_sha "${CLIENT_TMP}/src_0_17.bin" "${ROOT_DIR}/vide.bin"
check_sha "${CLIENT_TMP}/src_2048_153.bin" "${ROOT_DIR}/un_octet.bin"
check_sha "${CLIENT_TMP}/src_16384_51.bin" "${ROOT_DIR}/exact_chunk.bin"
check_sha "${CLIENT_TMP}/src_40000_68.bin" "${ROOT_DIR}/multi_chunks.bin"
check_sha "${CLIENT_TMP}/src_3145728_85.bin" "${ROOT_DIR}/gros_3mo.bin"
check_sha "${CLIENT_TMP}/apres_refus.bin" "${ROOT_DIR}/sous_dossier/apres_refus.bin"

if [[ "${SHA_OK}" -eq 1 ]]; then
    echo "[OK]    Verification SHA-256 externe de tous les fichiers recus"
fi

# Arrêt propre du serveur par SIGTERM et contrôle du code de retour
kill -TERM "${SERVER_PID}"
set +e
wait "${SERVER_PID}"
SRV_RC=$?
set -e
SERVER_PID=""

if [[ "${SRV_RC}" -ne 0 ]]; then
    echo "[ECHEC] Code retour serveur non nul apres SIGTERM : ${SRV_RC}"
    cat "${SERVER_LOG}"
    if [[ "${USE_VALGRIND}" -eq 1 && -f "${VALGRIND_LOG}" ]]; then
        cat "${VALGRIND_LOG}"
    fi
    exit 1
fi
echo "[OK]    Arret propre du serveur par SIGTERM (code retour 0)"

if [[ "${TEST_RC}" -ne 0 || "${SHA_OK}" -ne 1 ]]; then
    exit 1
fi

echo "Tous les tests cmd_upload ont reussi."
exit 0