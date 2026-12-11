#!/usr/bin/env bash
set -euo pipefail

PORT=2129
PASSWORD="secret_test_remove"
TMP_BASE=$(mktemp -d /tmp/ftp_remove_test.XXXXXX)
ROOT_DIR="$TMP_BASE/root"
OUTSIDE_DIR="$TMP_BASE/outside"
SRV_PID=""

cleanup() {
    if [ -n "$SRV_PID" ] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill -INT "$SRV_PID" 2>/dev/null || true
        wait "$SRV_PID" 2>/dev/null || true
    fi
    rm -rf "$TMP_BASE"
}
trap cleanup EXIT

# 1. Compilation stricte
make STRICT=1
make STRICT=1 test_remove

# 2. Préparation de l'arborescence de test
mkdir -p "$ROOT_DIR/dossier_plat"
mkdir -p "$ROOT_DIR/arbre/niv1/niv2/niv3"
mkdir -p "$OUTSIDE_DIR/dossier_externe"

echo "contenu simple" > "$ROOT_DIR/fichier.txt"
echo "dans dossier plat" > "$ROOT_DIR/dossier_plat/a.txt"
echo "profond" > "$ROOT_DIR/arbre/niv1/niv2/niv3/profond.txt"
echo "garder ce fichier" > "$ROOT_DIR/survivant.txt"

echo "ne pas toucher" > "$OUTSIDE_DIR/externe_piege.txt"
echo "cible protegee" > "$OUTSIDE_DIR/cible_protegee.txt"
echo "secret externe" > "$OUTSIDE_DIR/dossier_externe/secret.txt"

# Lien symbolique dans la racine pointant vers l'extérieur
ln -s "$OUTSIDE_DIR/cible_protegee.txt" "$ROOT_DIR/lien_vers_exterieur"

# 3. Lancement du serveur en arrière-plan
./server -p "$PASSWORD" -P "$PORT" -r "$ROOT_DIR" &
SRV_PID=$!
sleep 0.2

# 4. Exécution du client de test
./test_remove "$PORT" "$PASSWORD" "$ROOT_DIR" "$OUTSIDE_DIR"

# 5. Vérification finale que survivant.txt est toujours présent
test -f "$ROOT_DIR/survivant.txt"

echo "=== TOUS LES TESTS DE SUPPRESSION ONT REUSSI ==="