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
    rm -rf $output_path
fi

project_items=(main.gd main.tscn project.godot)
for item in "${project_items[@]}" addons/pebble-sim/pebble_sim.gdextension; do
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
    matches=(addons/pebble-sim/bin/libpebble_sim.linux."${target}".*.so)
    if [ "${#matches[@]}" -eq 0 ]; then
        echo "error: missing ${target} library in addons/pebble-sim/bin/ (did you build both targets?)" >&2
        exit 1
    fi
    libs+=("${matches[@]}")
done

launch_wrapper="addons/pebble-sim/bin/pebble_sim_launch_wrapper"
if [ ! -x "$launch_wrapper" ]; then
    echo "error: missing $launch_wrapper (did you build the extension?)" >&2
    exit 1
fi

for item in "PebbleOS/build/pebbleos" "PebbleOS/build/system_resources.pbpack"; do
    if [ ! -e "$item" ]; then
        echo "error: missing required item: $item (did you build the simulator?)" >&2
        exit 1
    fi
done

# The extension, its libraries, and the simulator artifacts are installed as an
# addon so consumers can drop the directory into a project.
addon_path="$output_path/addons/pebble-sim"

mkdir -- "$output_path"
cp -R -- "${project_items[@]}" "$output_path/"
mkdir -p -- "$addon_path/bin"
cp -- addons/pebble-sim/pebble_sim.gdextension "$addon_path/"
cp -- "${libs[@]}" "$addon_path/bin/"
cp -- "$launch_wrapper" "$addon_path/bin/"
cp -- "PebbleOS/build/pebbleos" "$addon_path/"
cp -- "PebbleOS/build/system_resources.pbpack" "$addon_path/"

#tar -Jcf "${output_path}.tar.xz" -C "$(dirname -- "$output_path")" "$(basename -- "$output_path")"
#rm -rf -- "$output_path"
