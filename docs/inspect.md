# inspect

Reports statistics about a `.gltf` or `.glb` file, or a chain's last stage, for the scene it shows: the default scene, or the first one. It prints text, or with `--json` the [inspection report](inspect-report.md).

```sh
meshtinker inspect scan.glb
meshtinker inspect --json scan.glb
meshtinker inspect work/
```

It reports:

- the files the model consists of, with their sizes, and those it refers to (`requires`): a missing one rejects the model;
- the extensions it uses and requires;
- the scene's name, its first named root node, and its exact world-space bounds;
- meshes, primitives, vertices and triangles, each mesh counted once, and primitives by encoding (plain, meshopt, Draco, quantized);
- every image: format, size, bytes, the material slots that use it, and its texture occupancy, the fraction of its texels a renderer samples ([objtools' definition](https://github.com/sdumetz/objtools/wiki/Texture-occupancy)).

Bounds read every vertex the scene draws, decoding meshopt, Draco and quantized data, and occupancy rasterizes every UV triangle into a coverage map in a workspace file.

`--no-data` is for uploads, whose files arrive in any order. It reads only the `.gltf`, or the GLB's JSON chunk, and lists the files the model still needs, in the shape mesh2gltf's `--inspect` uses for OBJ files. References are checked from their text alone: what a full read refuses is rejected the same way (`reference-refused` for a buffer, `missing-image` for an image). The figures that need the files are left out, and the report says `"data": false`.

## Options

| Option | Default | |
| --- | --- | --- |
| `--no-data` |  | Read only the `.gltf`, or the GLB's JSON chunk, and nothing it refers to: list the files the model needs, without the figures that read them. |

`inspect` also takes the [common options](commands.md#common-options).
