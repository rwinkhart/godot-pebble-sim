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

items=(bin main.gd main.tscn pebble_sim.gdextension project.godot)
for item in "${items[@]}"; do
    if [ ! -e "$item" ]; then
        echo "error: missing required item: $item (did you run scons?)" >&2
        exit 1
    fi
done

for item in "PebbleOS/build/pebbleos" "PebbleOS/build/system_resources.pbpack"; do
    if [ ! -e "$item" ]; then
        echo "error: missing required item: $item (did you build the simulator?)" >&2
        exit 1
    fi
done

mkdir -- "$output_path"
cp -R -- "${items[@]}" "$output_path/"
cp -- "PebbleOS/build/pebbleos" "$output_path/"
cp -- "PebbleOS/build/system_resources.pbpack" "$output_path/"

tar -Jcf "${output_path}.tar.xz" -C "$(dirname -- "$output_path")" "$(basename -- "$output_path")"
rm -rf -- "$output_path"
