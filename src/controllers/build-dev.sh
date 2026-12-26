#!/usr/bin/env bash
# Build a temporary controller install from the local SNES UI export.
# Usage: bash src/controllers/build-dev.sh [clover-ui-resources.tar.gz | dump-dir] [output-dir]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
stock=${1:-clover-ui-resources.tar.gz}
out=${2:-../controller-ui-dev}
[[ ! -e $out && ! -L $out ]] || { echo "Choose a new output directory: $out" >&2; exit 1; }
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
stage="$scratch/build"
if [[ -f $stock ]]; then
    mkdir "$scratch/stock"
    tar -xzf "$stock" -C "$scratch/stock" init.json dependencies.json resources/defaultscene.scn resources/scripts/sys_menubaru.lua
    stock="$scratch/stock"
fi
python3 "$here/prepare-controller-ui.py" "$stock" "$stage"
bash "$here/../../tools/controllers/build-helpers.sh" "$stage"
mkdir -p "$(dirname "$out")"
mv -T "$stage" "$out"
echo "Prepared $out for the temporary developer install."
