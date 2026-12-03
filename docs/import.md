# import

Rewrites a `.gltf` or `.glb` file in the [normalized profile](normalized-profile.md), or starts a [chain](chains.md) with it.

```sh
meshtinker import scan.glb scan.gltf
meshtinker import scan.glb work/            # creates a chain
```

- **The profile:** one `.gltf`, one `.bin` and the images as separate files, with only the default scene and what it uses. Geometry and image encodings (meshopt, Draco, quantization, WebP, KTX2), unknown extensions and `extras` are kept as they are. Importing an imported file writes identical files.
- **Optional in file mode:** every other command normalizes its input the same way in memory. Running `import` first makes them read their input front to back.
- **Report:** the same statistics as [`inspect`](inspect.md), for the files written. Both run the same pipeline, so they accept and reject the same files.
- **Chains:** given a directory instead of a `.gltf`, `import` creates a chain there, with the model as stage 000. The directory must be new or empty. Stage 000 records in `lossy` what the source was already through: Draco or quantized geometry, and JPEG, WebP and KTX2 images. Files are copied with a reflink where the file system has one, never linked to the source.

## Options

`import` has no options of its own; it takes the [common options](commands.md#common-options).
