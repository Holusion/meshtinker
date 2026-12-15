# rebake

> **Planned, not built yet.** This page is the design the work follows: the steps are in TODO.md, and the choices still open are listed there under "Pending decisions". Once the command exists, this page describes it and moves to the Commands section.

Bakes the textures of a detailed model onto a simplified version of it, through a new UV atlas. Geometry simplified this way can go far below what [`simplify`](simplify.md) reaches while it keeps the old UVs, and keep the look of the original.

```sh
meshtinker simplify --positions-only --error 0.01 scan.glb low.gltf
meshtinker rebake low.gltf baked.gltf --source scan.glb --size 1024

meshtinker simplify --positions-only --error 0.01 work/
meshtinker rebake work/
```

- **Two models in, one out.** The input is the low-poly model, whose geometry is kept. `--source` is the detailed one, whose textures are read. In a chain, the source is an earlier stage of the same chain ([In a chain](#in-a-chain)).
- **One material, one atlas:** the output has new texture coordinates and one base color texture of `--size` texels, a PNG. Run `ktx` or `avif` after it.
- **Geometry stays:** positions and triangles don't move. Vertices are only split along the new UV seams, at their exact positions, so tile borders still match their neighbours.
- **Report:** texels filled, samples that hit, fell back or missed, and the hit distances, to catch a bad bake from the JSON alone ([Report](#report)).

## Why

`simplify` keeps the source's texture coordinates, and that sets a floor under the face count:

- meshoptimizer never collapses across a UV seam, and scans have many: their charts are small and fragmented.
- `simplify` locks the borders that primitives share, so that tiles don't crack.

On a photogrammetry terrain (the Palmyre site, 475 million faces in 92 UDIM tiles), keep-UV simplification stalls at 60 to 150 faces/m², where a thumbnail needs a few thousand faces for a whole tile. Shrinking a fragmented atlas to 512 or 1024 texels also bleeds colour across its charts.

`rebake` drops the old UVs. Simplification then only follows the surface (`simplify --positions-only`), and the textures are carried across by sampling the detailed model at each texel of a new atlas.

## Making the low-poly model

`rebake` doesn't simplify: it bakes onto whatever low-poly model it gets, so a model made by hand or by another tool works too. The usual way is `simplify --positions-only`, planned with it:

- **Positions only:** every triangle primitive of the scene is merged in world space and welded by position. It's simplified with no attributes, so there are no seams, and no locks between primitives, since they are one now. Open borders keep meshoptimizer's default handling: collapses along a border stay on it, so a tile's edge keeps its shape within the error.
- **Output:** one mesh with one primitive, `POSITION` and `NORMAL` (smooth, as [`normals`](normals.md) writes them), and no material, so the old materials, textures and images are pruned. The stage looks untextured until `rebake` runs.
- **Report:** besides `simplify`'s figures, the distance from the input's open-border vertices to the output's borders (largest and 99th percentile). A caller that hides cracks between tiles of different levels, with skirts for instance, sizes them from it: meshoptimizer's error is an estimate, and the measured distance is 1.5 to 2 times it ([simplify.md](simplify.md#how-far-the-error-is-from-the-distance)).
- `--lock-border`, also planned, keeps open-border vertices in place (`meshopt_SimplifyLockBorder`), for tile sets whose levels must meet exactly.

Skirts (strips hanging from a tile's edge to hide cracks between tiles at different levels) are left to the tiler that cuts the tiles. Only it knows which open edges are cuts between tiles and which are holes in the scan. Skirts also need an up axis, which only terrain has.

## How it works

### 1. The new atlas

- **Charts:** xatlas `Generate` (`ComputeCharts`, then `PackCharts`) on the low-poly model, all primitives together. Any UVs the low-poly model has are replaced. The low-poly model is small by design, so xatlas's memory (about 65 bytes a face, [uv.md](uv.md#time-and-memory)) doesn't matter.
- **Size:** square, `--size` texels a side, rounded up to a multiple of 4 for `ktx`. xatlas packs at the resolution that fills it.
- **Padding:** `--padding` texels between charts. Every texel no chart covers is filled by push-pull from the baked ones (the code `uv` uses, moved into a shared namespace), so mipmaps don't mix colour with black. Neighbouring charts still blend at the mip levels where they meet: keeping them apart down to a 32-texel mip needs `size/32` texels of padding.

### 2. Rays from the low-poly surface to the source

Each texel a chart covers is sampled at `--samples` × `--samples` points: outputs are often 8 to 30 times smaller than the source, and one sample per texel would alias. For each sample point p on the low-poly surface, with normal n:

- **n is a smooth normal computed from positions,** without creases, whatever the low-poly model's `NORMAL` holds. Creases would give two ray directions at one edge, and a visible seam in the bake. Blender's bake does the same with its cage ("Selected to Active", cage extrusion).
- **One ray covers both sides:** from p + D·n towards −n, over 2D. Of the source triangles it crosses, only those facing the same way as the low-poly surface count (source normal · n > 0), so the back of a wall or the underside of an overhang is never sampled. The hit nearest p wins.
- **Fallback:** with no hit, the nearest point of the source within D, with the same facing test. MeshLab's "Transfer: Texture to Texture" uses only this closest-point search, which goes wrong in concave places and on thin parts. Here it is a fallback.
- **Miss:** with neither, the sample is dropped. A texel with no sample left is filled by push-pull like the padding. Both are counted.

**D is measured, not asked for.** `rebake` builds the source's spatial index first anyway. It then measures the closest-point distance from sample points spread over the low-poly surface to the source, and takes twice the 99th percentile. That works in file mode, where no chain records the simplification error, and it uses the real distance rather than meshoptimizer's estimate. The report gives D. An override is planned only if a model needs one, and then as a fraction of the scene's size, like `simplify --error`.

**The spatial index is meshtinker's own:** a bounding volume hierarchy over clusters of source triangles, made with meshoptimizer's `meshopt_buildMeshletsSpatial` (clusters for ray tracing), in `common::LargeArray`s. It stays within the heap budget and spills to memory-mapped workspace files beyond, like every per-face working array ([files-and-memory.md](files-and-memory.md)). Embree would be faster, but its index lives on the heap, 1 to 2 GB for a 20-million-face source, and it is a large dependency to download and build. tinybvh's allocators and C++17 support weren't checked. The rays are few: a 1024² atlas at 2×2 samples is 4 million rays. Embree stays the fallback if measurements show the rays dominate the time.

### 3. Sampling the source's images, one at a time

Decoded images are held one at a time ([images.md](images.md#memory-and-threads)), but samples next to each other can land on different source images. So the bake runs in two passes:

1. **Hits:** every sample's hit is recorded in the workspace (source primitive, triangle and barycentric coordinates, 16 bytes), with no image decoded. The samples are then bucketed by the source image they need.
2. **Colours:** each source image is decoded once, with its mip pyramid, and its samples are read from it. The mip level is chosen from the sample's footprint on the source: the distance in source UVs between the hits of neighbouring samples. Filtering is done in linear light, and the result is written as sRGB. Each sample is multiplied by its source material's `baseColorFactor` and by the source's `COLOR_0` if any. The samples of a texel are averaged in a float accumulator.

Both passes run on every core: passes over rows of the atlas, then over the samples of one image.

### 4. Output

- The low-poly model with `TEXCOORD_0` from the new atlas, its other texture coordinates, `COLOR_0` and `TANGENT` removed, and its `NORMAL` kept (written smooth if missing).
- One material on every primitive, with the baked base color (factor 1) and the alpha mode and double-sidedness of the source's materials. Its metallic and roughness factors come from the source's materials too. Where source materials disagree, the material covering most of the source's area wins, with a counted warning (`rebake-materials-differ`).
- Source normal, occlusion, metallic-roughness and emissive textures aren't baked yet: each is a counted warning (`rebake-slot-dropped`). Scans rarely have them.
- The image is a PNG named after the source's stem. A PNG is no lossy round, so `rebake` records none in a chain. The source's own rounds are already in the chain's record.

### Limits

- **KTX2 sources** can't be decoded: run `rebake` before `ktx`, as `uv` is run ([images.md](images.md#formats)).
- **Skinned and morphed meshes,** and animated nodes, have no single surface to sample. They are left out of the source with a counted warning.
- **Source UVs outside [0, 1]** on a `REPEAT` sampler are sampled wrapped, which is what a viewer shows.

## In a chain

`rebake` reads two stages: the last one, the low-poly model, and an ancestor, the source. Every stage of a chain stays on disk and never changes, and `stage.json` names each stage's `parent` ([chaining.md](chaining.md#stagejson)).

- **The source is the newest ancestor not yet simplified:** following `parent` from the last stage, the first stage whose `lossy.simplificationError` is absent or 0. That keeps what `weld` and `normals` did before `simplify`, at full resolution. `--source-stage N` picks another one, as `export --stage` does.
- This is a new command kind in `cli::Command`: a transform that also reads an ancestor stage. In file mode it takes `--source` instead. The source's own files follow the [reference rules](../AGENTS.md#command-line-conventions), relative to its own folder: a source whose images live elsewhere needs `--trusted`.

## Options

Planned. `test/cli/docs_options_test.cpp` checks this table against `--help` once the command exists.

| Option | Default | |
| --- | --- | --- |
| `--source FILE` | | The detailed model whose textures are baked. Required in file mode. |
| `--source-stage N` | | In a chain, the stage to read the source from, instead of the newest stage before simplification. |
| `--size N` | 2048 | The side of the baked texture, in texels. |
| `--samples N` | 2 | Samples per texel along each axis. |
| `--padding N` | 4 | Texels between charts. |

## Report

The shape, with illustrative figures:

```json
{
  "source": {"stage": "002-normals-x3k9a", "primitives": 12, "faces": 7400000, "images": 8},
  "target": {"primitives": 1, "faces": 4800, "vertices": {"before": 2510, "after": 3122}},
  "atlas": {"size": [1024, 1024], "charts": 214, "occupancy": 0.71},
  "maxDistance": 0.0023,
  "texels": {"total": 1048576, "covered": 744489, "sampled": 741200, "filledByPushPull": 307376},
  "samples": {"total": 2977956, "hit": 2950000, "fallback": 26100, "missed": 1856},
  "hitDistance": {"mean": 0.00031, "p95": 0.0009, "max": 0.0021},
  "time": 41.2,
  "files": ["..."],
  "diagnostics": []
}
```

`maxDistance` (D) and `hitDistance` are relative to the scene's size, as `simplify`'s error is. A tiler watching many tiles flags those with a high share of `fallback` or `missed` samples, or a `hitDistance.max` close to `maxDistance`.

## Validation

There is no reference output to compare against, so ctest checks properties ([validation.md](validation.md)):

- **A source whose colour encodes its position:** each texel's colour is a function of its point in space. The baked colour at any point of the low-poly surface must then be close to that function at the nearest source point, whatever atlas xatlas made. It is checked at random points in every low-poly triangle, on a source of several primitives, materials and images.
- **A thin wall** with a different colour on each side, closer together than D: each side bakes its own colour.
- **A low-poly edge past the source's edge:** the fallback fills it, and the report counts it.
- **Padding:** the mip at `size/32` of the atlas has no black texel.
- **On real models:** `tools/validate.mjs`, renders of source and output (`tools/viewer/`) at the same face count against `simplify` with kept UVs, and Blender's bake ("Selected to Active") of the same pair as an independent reference. Palmyre's tiles are the first real case.

## Later

- **A normal map** from the same rays: the source's normal in the low-poly's tangent space, with `TANGENT` written from `meshopt_generateTangents` (MikkTSpace-compatible). Without `TANGENT`, three.js derives tangents from screen-space derivatives, which wouldn't match the bake.
- **Top-down charts for terrain:** faces turned up (n · up over a threshold) and visible from above get large orthographic charts along the up axis, with rays along it. The rest get xatlas's charts. Large charts are what keeps mips from bleeding at 512 and 1024.
- **Other slots** (normal, occlusion, metallic-roughness, emissive) baked from the source.
- **`optimize`** choosing `rebake` when `simplify` can't reach a face budget with kept UVs.
