# Chains

Most glTF tools read one file and write another, and a pipeline of several steps is a script that names every file in between. meshtinker's commands can work that way, but they are built to run on a *chain*: a directory that keeps the result of every step as a numbered *stage*. Each command reads the last stage and adds its own.

```sh
meshtinker import scan.glb work/       # creates the chain, with stage 000
meshtinker weld work/                  # adds stage 001, built on 000
meshtinker simplify work/              # adds stage 002, built on 001
meshtinker ktx work/
meshtinker compress work/
meshtinker inspect work/               # reports on the last stage
meshtinker export work/ scan-opt.glb   # writes the last stage as one .glb
```

`optimize` runs the same commands on a chain of its own, in its workspace ([optimize.md](optimize.md)). A chain is how to run a different sequence, or to look at each step's result.

## Why chains

- **No file names to wire.** A transform takes the chain alone, and the chain decides where its stage goes. A step can be added or dropped without renaming anything.
- **Every step is kept.** Each stage is a complete model, which `inspect` reports on and `export --stage N` writes out, so a step that went wrong can be found by looking at the stages before it. Stages are never changed once written, and stay until `export --remove-chain`.
- **The model is normalized once.** `import` rewrites the input in the [normalized profile](normalized-profile.md), laid out to be read front to back with little memory. Every later command reads it as it is. In file mode, each command normalizes its input in memory again.
- **The chain remembers what was lost.** Each stage records the lossy rounds the model has been through: compressed or quantized geometry in the source, JPEG images, simplification error, quantization. A command about to quantize geometry that was quantized already warns (`repeated-quantization`).
- **Stages are cheap.** A file a stage leaves as it was, such as the textures of a geometry step or the geometry of a texture step, is a hard link to the previous stage's, not a copy.
- **Nothing is half-written.** A stage appears only once its command succeeds: a failed or interrupted command leaves the chain as it was. One command at a time adds a stage, and another one fails at once with exit code 4 (`chain-in-use`). `inspect` and `export` can read meanwhile.

## Using a chain

- **`import` creates it** when its output isn't a `.gltf` file: a new directory, whose parent must exist, or an empty one. The first stage, 000, holds the normalized model, and its report has the model's statistics, as `inspect` gives them. Put the chain on a real disk: the commands use it as their workspace, for working files that don't fit in memory.
- **Transforms add a stage:** `normals`, `weld`, `dedup`, `simplify`, `uv`, `ktx`, `avif` and `compress`. Given a chain, they take no output, and giving one is a command-line error (exit code 2).
- **`inspect work/`** reports on the last stage.
- **`export work/ out.glb`** writes the last stage as `.glb`, or as `.gltf` with its `.bin` and images. `--stage N` writes another stage, and `--remove-chain` removes the chain once the output is written.
- **`placeholder`** and **`optimize`** read and write files only.

A command treats its input as a chain when it is a directory holding `chain.json`. Given a file, every command works in file mode, as other tools do: `meshtinker simplify in.glb out.gltf`.

## What a chain holds

```
work/
  chain.json
  000-import-k3v9q/    scan.gltf  scan.bin  scan_texture_0.png  stage.json
  001-weld-7xd2m/      scan.gltf  scan.bin  scan_texture_0.png  stage.json
  002-simplify-p0a4c/  ...
```

Each stage is a folder holding a `.gltf` model with its files, under the source's name, and `stage.json`: the command and its arguments, its JSON report, the stage it was built on and the lossy rounds so far. Any glTF viewer opens a stage's model, and `jq` reads `stage.json`.

[How chains work](chaining.md) has the layout, the records and the reasons behind them.
