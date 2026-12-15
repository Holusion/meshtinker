# Meshtinker

Perform various analysis and optimizations on glTF files, with an emphasis on low memory usage.

`meshtinker` is the optimizing engine used in [eCorpus](https://ecorpus.eu).

## Installing

Linux binaries for x86_64 and arm64 are on the [releases](https://github.com/Holusion/meshtinker/releases) page. To install the latest in `/usr/local` (on ARM, replace `x86_64` with `arm64`):

```sh
curl -L https://github.com/Holusion/meshtinker/releases/latest/download/meshtinker-linux-x86_64.tar.gz \
  | sudo tar -xz -C /usr/local --strip-components=1
meshtinker --help
```

Without root, use `-C ~/.local` and no `sudo`: the commands then go in `~/.local/bin`, which has to be on your `PATH`.

[Installing and building](docs/installing.md) has the supported systems and processors, checksums, updating, uninstalling and building from source.

## Chains

meshtinker's commands are built to run one after another on a *chain*: a directory that keeps each command's result as a numbered stage. No file names need wiring, and every step's result can be inspected.

```sh
meshtinker import scan.glb work/       # creates the chain, with stage 000
meshtinker simplify work/              # adds a stage built on the last one
meshtinker compress work/
meshtinker inspect work/               # reads the last stage
meshtinker export work/ scan-opt.glb   # writes the last stage as .glb or .gltf
```

[how they work, and why](docs/chains.md).

## Usage

```console
$ meshtinker --help
Analyse and optimize glTF 2.0 assets, using little memory.

Usage: meshtinker <command> [args...]
       meshtinker help <command>
       meshtinker --version
```

Standalone commands take a model file:

| Command | |
| --- | --- |
| [`optimize`](docs/optimize.md) | Optimize a model in one step, with eCorpus's quality presets: runs the chain commands for you |
| [`inspect`](docs/inspect.md) | Report statistics: files, extensions, bounds, geometry, images and their texture occupancy. Reads a chain's last stage too |
| [`placeholder`](docs/placeholder.md) | Build a low-poly stand-in, to show while the model is processed |

Chain commands each do one step. They run on a [chain](#chains), `meshtinker <command> work/`, or from file to file, `meshtinker <command> in.glb out.gltf`:

| Command | |
| --- | --- |
| [`import`](docs/import.md) | Start a chain, or rewrite a model in the normalized profile |
| [`normals`](docs/normals.md) | Write smooth normals where a model has none, or flat ones |
| [`weld`](docs/weld.md) | Merge identical vertices |
| [`dedup`](docs/dedup.md) | Store identical images, materials, meshes and accessors once |
| [`simplify`](docs/simplify.md) | Reduce the triangles, within an error bound |
| [`rebake`](docs/rebake.md) | Bake a detailed model's textures onto a simplified one |
| [`uv`](docs/uv.md) | Pack the UV charts tighter, and bake the textures to match |
| [`ktx`](docs/ktx.md) | Encode the images as KTX2, which stays compressed on the GPU |
| [`avif`](docs/avif.md) | Encode the images as AVIF, smaller to download |
| [`compress`](docs/compress.md) | Compress the geometry with meshopt |
| [`export`](docs/export.md) | Write the last stage of a chain as a `.gltf` or `.glb` file |

Every command follows the same conventions ([details](docs/commands.md)):

- Data goes to stdout, and everything else (progress, warnings, errors) to stderr. `--json` prints the result as one JSON object, even on failure.
- Outputs are never overwritten, and appear only once the command succeeds.
- A model may only reference files inside its own folder, unless `--trusted` is given.


### Exit codes

| number | reason |
| --- | --- |
| `0` | success |
| `1` | input rejected |
| `2` | wrong command line |
| `3` | a resource limit reached (disk, quota, memory) |
| `4` | another problem with the machine, 70 internal error |
