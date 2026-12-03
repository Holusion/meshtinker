# Installing and building

The README has the short install. This page has the details: what a release holds and runs on, checking it, installing without root, building from source and publishing a release.

## Releases

Each [release](https://github.com/Holusion/meshtinker/releases) has Linux binaries for x86_64 and arm64, `meshtinker-linux-<arch>.tar.gz`, and their `SHA256SUMS`. An archive holds one folder, `meshtinker-linux-<arch>/`, with:

- `bin/`: the `meshtinker` wrapper and one `meshtinker-<command>` executable per command. Keep them in one folder: the wrapper looks for the commands in its own directory first, then on `PATH`.
- `share/doc/meshtinker/`: meshtinker's license and those of the libraries compiled into it.

The binaries need only the system C library. They are built on Rocky Linux 8, and run on it and on later distributions, such as RHEL 8, Debian 10, Ubuntu 20.04 (natively or under WSL) and the `node:22-slim` image.

On x86-64, encoding KTX2 (`ktx`, and `optimize`'s texture step) needs an x86-64-v2 processor (SSE 4.1), as nearly every x86-64 processor made since 2013 is. On an older one, `ktx` exits with 4 (`cpu-unsupported`); the other commands run.

## Installing by hand

To check the archive before installing it, in `/usr/local` (use `arm64` for ARM machines):

```sh
curl -LO https://github.com/Holusion/meshtinker/releases/latest/download/meshtinker-linux-x86_64.tar.gz
curl -LO https://github.com/Holusion/meshtinker/releases/latest/download/SHA256SUMS
sha256sum --ignore-missing -c SHA256SUMS
sudo tar -xzf meshtinker-linux-x86_64.tar.gz -C /usr/local --strip-components=1
```

`--strip-components=1` drops the archive's top folder, so that `bin/` and `share/` land in `/usr/local`. Without root, install in `~/.local` instead, with `-C ~/.local` and no `sudo`. The commands then go in `~/.local/bin`, which has to be on `PATH`: most distributions add it to a login shell's `PATH` only once the folder exists, so it may take a new login, or a line in your shell's profile.

To update, install the new release over the old one. To uninstall, remove `bin/meshtinker`, `bin/meshtinker-*` and `share/doc/meshtinker/` from the prefix:

```sh
sudo rm /usr/local/bin/meshtinker /usr/local/bin/meshtinker-*
sudo rm -r /usr/local/share/doc/meshtinker
```

## Building from source

Requires CMake 3.20, a C++17 compiler and Perl. Most dependencies are vendored. The AVIF and WebP libraries, and nasm to assemble libaom, are downloaded at pinned versions by the first build, which needs network access for it, unless they are seeded for an offline build ([vendor/README.md](https://github.com/Holusion/meshtinker/blob/main/vendor/README.md#downloaded-at-build-time)). Add `-DMESHTINKER_WARNINGS_AS_ERRORS=ON` to the first `cmake` to make warnings errors, as CI does.

```sh
cmake -S . -B build && cmake --build build && ctest --test-dir build
build/meshtinker <command> [args...]
```

`build/` then holds the `meshtinker` wrapper and one `meshtinker-<command>` executable per command. They need only the system C library.

To install them, for instance in `~/.local/bin`, build a release in its own directory and install it:

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release
cmake --install build/release --prefix ~/.local --strip
```

The wrapper looks for the commands in its own directory first, so they stay together. The licenses go in `share/doc/meshtinker/`. `--strip` removes debug symbols, which the default build type (RelWithDebInfo) keeps. To update, run the last two commands again. To uninstall, run `xargs rm < build/release/install_manifest.txt`.

## Publishing a release

Set the version in `project()` in `CMakeLists.txt`, then push a tag `v<version>`, such as `v0.1.0`. CI builds and tests the binaries, and creates the release once every CI job has passed. A tag that doesn't match the version fails the build.
