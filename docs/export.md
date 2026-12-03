# export

Writes a chain's last stage as a `.gltf`, with its `.bin` and images beside it, or as one `.glb`, by the output's extension.

```sh
meshtinker export work/ scan-opt.glb
meshtinker export --stage 1 work/ step1.gltf
```

- **As the stage holds it:** in the normalized profile. A `.glb` puts the images in its binary chunk, each in a buffer view with its `mimeType`. A GLB can't exceed 4 GiB: a larger model fails with `glb-too-large`, and can be written as `.gltf`.
- **Copies:** the output's files are copies (reflinks where the file system has them), never links to the chain's.
- **`--remove-chain`** removes the chain's directory once the output is written, under the chain's lock: `chain.json` first, then everything else in it, other files included. The chain's files become the output's by hard link instead of by copy. An output inside the chain's directory is refused (exit code 2), and a directory that can't be removed, such as a mount point, is left empty (`chain-directory-kept`).
- **`--stage N`** on a chain without that stage fails with `stage-missing` (exit code 1).

## Options

| Option | Default | |
| --- | --- | --- |
| `--stage N` |  | Write the stage with this number instead of the last: 0 is `import`'s. |
| `--remove-chain` |  | Remove the chain's directory, with everything in it, once the output is written. |

`export` also takes the [common options](commands.md#common-options).

## Report

The report gives the stage written and the files, with their sizes. With `--json`:

```json
{
  "format": 1,
  "tool": {"name": "meshtinker-export", "version": "0.1.0"},
  "stage": "003-simplify-k2x9q",
  "files": [
    {"role": "gltf", "name": "model.gltf", "byteSize": 1106},
    {"role": "buffer", "name": "model.bin", "byteSize": 140},
    {"role": "image", "name": "color.png", "byteSize": 214}
  ],
  "removedChain": false,
  "diagnostics": []
}
```

- `stage` is the stage written: the name of its folder in the chain.
- `files` lists the files written, the `.gltf` or `.glb` first, with `role` one of `gltf`, `glb`, `buffer` and `image`, the file `name` in the output's directory, and its `byteSize`. A `.glb` output is one `glb` entry.
- `removedChain` says whether `--remove-chain` removed the chain.
- `format`, `tool`, `diagnostics` and, on failure, `error` are as in every command ([Output and logs](commands.md#output-and-logs)).
