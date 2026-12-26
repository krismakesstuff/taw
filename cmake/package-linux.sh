#!/bin/sh
# Packages a finished Linux build as dist/<name>.tar.gz, then unpacks it somewhere else and runs
# it from there, so a package that only works beside its build folder fails here.
#   sh cmake/package-linux.sh taw-0.3.0-linux-x64
set -eu

name=$1
out=build/taw_artefacts/Release

rm -rf "dist/$name"
mkdir -p "dist/$name"
cp "$out/taw" LICENSE README.md THIRD_PARTY_NOTICES.md "dist/$name/"
cp -r "$out/plugins" "dist/$name/plugins" # taw's own plugins and their presets: taw looks beside itself
tar -C dist -czf "dist/$name.tar.gz" "$name"

try=$(mktemp -d)
trap 'rm -rf "$try"' EXIT
tar -C "$try" -xzf "dist/$name.tar.gz"
"$try/$name/taw" --version
"$try/$name/taw" --new "$try/song"
"$try/$name/taw" --exec "$try/song" "add inst taw drums" | tee "$try/said"
grep -q "taw Drums" "$try/said"
