#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 <output-path>" >&2
    exit 1
fi

output_path="$(realpath -m -- "$1")"

# set working directory to where the script resides
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

if [ -e "$output_path" ]; then
    echo "error: output path already exists: $output_path" >&2
    exit 1
fi

items=(main.gd main.tscn pebble_sim.gdextension project.godot)
for item in "${items[@]}"; do
    if [ ! -e "$item" ]; then
        echo "error: missing required item: $item" >&2
        exit 1
    fi
done

# The editor loads the debug library and release exports load the release one,
# so a portable project needs both.
shopt -s nullglob
libs=()
for target in template_debug template_release; do
    matches=(bin/libpebble_sim.linux."${target}".*.so)
    if [ "${#matches[@]}" -eq 0 ]; then
        echo "error: missing ${target} library in bin/ (did you build both targets?)" >&2
        exit 1
    fi
    libs+=("${matches[@]}")
done

for item in "PebbleOS/build/pebbleos" "PebbleOS/build/system_resources.pbpack"; do
    if [ ! -e "$item" ]; then
        echo "error: missing required item: $item (did you build the simulator?)" >&2
        exit 1
    fi
done

mkdir -- "$output_path"
cp -R -- "${items[@]}" "$output_path/"
mkdir -- "$output_path/bin"
cp -- "${libs[@]}" "$output_path/bin/"
cp -- "PebbleOS/build/pebbleos" "$output_path/"
cp -- "PebbleOS/build/system_resources.pbpack" "$output_path/"

#tar -Jcf "${output_path}.tar.xz" -C "$(dirname -- "$output_path")" "$(basename -- "$output_path")"
#rm -rf -- "$output_path"
