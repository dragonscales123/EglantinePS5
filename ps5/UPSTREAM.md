# Eglantine for the PS5, on the current core

This branch is upstream Eglantine (`nx2`) at the repository root, with the PS5 port in `ps5/`.

- `ps5/` comes from [heydemoura/EglantinePS5](https://github.com/heydemoura/EglantinePS5) at
  `75a552ff94`: the launcher, the PS5 runtime (`src/`, `headless/`), the build and packaging tools.
  Its copy of the emulator core is not here.
- The core's PS5 code is small and sits behind `__PROSPERO__`, `PS5_NATIVE` or
  `EDEN_JIT_ALIAS_LAYOUT`. `git diff upstream/nx2 -- src` shows all of it.

## Bringing in upstream

    git fetch upstream
    git merge upstream/nx2

## The app

Title `PPSA99232`, "Eglantine NX2", so it installs beside the released EglantinePS5 (`PPSA98515`).
Settings, saves, logs and caches are in `/data/eglantinenx2`. Keys, firmware and games are read from
`/data/eglantineps5` until another folder is chosen in Settings > Game files.

## Left out of the old port, for now

- compiled blocks shared between guest cores, the saved block list, and the 64-bit fastmem window
- compute shaders handed to RADV as NIR (`EDEN_PS5_NIR`)
- MihawkGen frame generation; a session set to it runs without frame generation
- the texture store (BC7) for ASTC textures converted ahead of time
- the performance overlay and the animated loading screen in the Vulkan renderer
- room ping and cancelling a room join
- its memory work inside the GPU caches, and its GPU queue deadlock fixes: the core has changed
  there since, and whether the PS5 still needs them has to be seen on the console

## Source checks

The checks at the end of `tools/build-headless-native.sh` were written for the old core and most
look for code that is not here. Build with `EDEN_SKIP_SOURCE_CHECKS=1` until they are reworked. One
of them, `check_slab_lifetime.py`, fails because upstream frees a kernel object before its
`PostDestroy` call; the old port had that order reversed.

## Building

See `docs/BUILDING.md`. The build scripts' `PATH` holds the system folders only; set
`EDEN_TOOLS_PATH` to add a folder of tools (CMake 3.31 or later, Meson, Ninja, ccache).
