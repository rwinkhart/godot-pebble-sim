#!/usr/bin/env python

# godot-cpp 10.0.0-stable needs an explicit API version; default to 4.7 and
# let `api_version=...` on the command line override it.
api_version = ARGUMENTS.get("api_version", "4.7")
Export("api_version")

env = SConscript("godot-cpp/SConstruct")

# The shared-memory contract lives in the PebbleOS submodule's SDL display
# driver (PebbleOS/drivers/display/sdl/sim_shm.h).
sdl_display_dir = Dir("#/PebbleOS/drivers/display/sdl").abspath
env.Append(CPPPATH=["src/", sdl_display_dir])

sources = Glob("src/*.cpp")

# One library per target, e.g.
# addons/pebble-sim/bin/libpebble_sim.linux.template_debug.x86_64.so;
# pebble_sim.gdextension lists both the debug and release paths.
library_name = "{}{}{}{}".format(
    env.subst("$SHLIBPREFIX"), "pebble_sim", env["suffix"], env.subst("$SHLIBSUFFIX")
)
library = env.SharedLibrary("addons/pebble-sim/bin/" + library_name, source=sources)

# Launches pebbleos after asking the kernel to kill it when Godot exits.
launch_wrapper = env.Program(
    "addons/pebble-sim/bin/pebble_sim_launch_wrapper",
    source=["src/pebble_sim_launch_wrapper.c"],
)
Default([library, launch_wrapper])
