
#!/usr/bin/env bash
set -Eeuo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="$HOME/.local/opt/gpredict-extended"

cd "$ROOT"

echo "=================================="
echo "       Gpredict Development"
echo "=================================="

# Build changed files
echo "[1/2] Building..."
make -j"$(nproc)"

# Make bundled maps available at the configured resource path
MAPS_SOURCE="$ROOT/pixmaps/maps"
MAPS_DEST="$PREFIX/share/pixmaps/gpredict/maps"

if [[ -d "$MAPS_SOURCE" ]]; then
    mkdir -p "$(dirname "$MAPS_DEST")"

    if [[ ! -e "$MAPS_DEST" && ! -L "$MAPS_DEST" ]]; then
        ln -s "$MAPS_SOURCE" "$MAPS_DEST"
    fi
fi

# Launch using the normal user configuration.
# Do not override XDG_CONFIG_HOME.
echo "[2/2] Launching Gpredict..."

exec "$ROOT/src/gpredict" "$@"
