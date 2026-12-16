# rebake

Bakes the textures of a detailed model onto a simplified version of it, through a new UV atlas. Geometry simplified this way can go far below what [`simplify`](simplify.md) reaches while it keeps the old UVs, and keep the look of the original.

```sh
meshtinker simplify --positions-only --error 0.01 scan.glb low.gltf
meshtinker rebake low.gltf baked.gltf --source scan.glb --size 1024

meshtinker simplify --positions-only --error 0.01 work/
meshtinker rebake work/
```

- **Two models in, one out.** The input is the low-poly model, whose geometry is kept. `--source` is the detailed one, whose textures are read. In a chain, the source is an earlier stage of the same chain ([In a chain](#in-a-chain)).
- **One material, one atlas:** the output has new texture coordinates and one base color texture, a PNG of at most `--size` texels a side. Run `ktx` or `avif` after it.
- **Geometry stays:** positions and triangles don't move. Vertices are only split along the new UV seams, at their exact positions, so tile borders still match their neighbours.
- **Report:** texels filled, samples that hit, fell back or missed, and the hit distances, to catch a bad bake from the JSON alone ([Report](#report)).
- **Speed:** on a terrain scan tile of 32 million faces and 31 8k images, onto 55,000 faces at 2048 texels: 207 s, with a heap of 800 MB ([Measurements](#measurements)).

## Why

`simplify` keeps the source's texture coordinates, and that sets a floor under the face count:

- meshoptimizer never collapses across a UV seam, and scans have many: their charts are small and fragmented.
- `simplify` locks the borders that primitives share, so that tiles don't crack.

On a photogrammetry terrain scan (475 million faces in 92 UDIM tiles), keep-UV simplification stalls at 60 to 150 faces/m², where a thumbnail needs a few thousand faces for a whole tile. Shrinking a fragmented atlas to 512 or 1024 texels also bleeds colour across its charts.

`rebake` drops the old UVs. Simplification then only follows the surface (`simplify --positions-only`), and the textures are carried across by sampling the detailed model at each texel of a new atlas.

## Making the low-poly model

`rebake` doesn't simplify: it bakes onto whatever low-poly model it gets, so a model made by hand or by another tool works too. The usual way is [`simplify --positions-only`](simplify.md#positions-only):

- **Positions only:** every triangle primitive of the scene is merged in world space and welded by position. It's simplified with no attributes, so there are no seams, and no locks between primitives, since they are one now. Open borders keep meshoptimizer's default handling: collapses along a border stay on it, so a tile's edge keeps its shape within the error.
- **Output:** one mesh with one primitive, `POSITION` and `NORMAL` (smooth, without creases), and no material, so the old materials, textures and images are pruned. The stage looks untextured until `rebake` runs.
- **Report:** besides `simplify`'s figures, the distance from the input's open-border vertices to the output's borders (largest and 99th percentile). A caller that hides cracks between tiles of different levels, with skirts for instance, sizes them from it: meshoptimizer's error is an estimate, and the measured distance is 1.5 to 2 times it ([simplify.md](simplify.md#how-far-the-error-is-from-the-distance)).
- `--lock-border` keeps open-border vertices in place (`meshopt_SimplifyLockBorder`), for tile sets whose levels must meet exactly.

Skirts (strips hanging from a tile's edge to hide cracks between tiles at different levels) are left to the tiler that cuts the tiles. Only it knows which open edges are cuts between tiles and which are holes in the scan. Skirts also need an up axis, which only terrain has.

## How it works

### 1. The new atlas

- **Charts:** xatlas `Generate` (`ComputeCharts`, then `PackCharts`) on the low-poly model, all primitives together. Any UVs the low-poly model has are replaced. The low-poly model is small by design, so xatlas's memory (about 65 bytes a face, [uv.md](uv.md#time-and-memory)) doesn't matter.
- **Size:** xatlas packs the charts at the scale that makes the atlas's longest side `--size` texels, or just under (it estimates the scale, and `rebake` repacks until it fits). The image is cropped to the atlas, each side rounded up to a multiple of 4 for `ktx`: it is square only when the charts are.
- **Padding:** `--padding` texels between charts. Every texel no sample reached is filled by push-pull from the baked ones (`image::fill`, which `uv` uses too), so mipmaps don't mix colour with black. Neighbouring charts still blend at the mip levels where they meet: keeping them apart down to a 32-texel mip needs `size/32` texels of padding. The default, 2, comes from the large terrain tile at 0.03 m and `--size 1024` (2,408 charts), compressed to ETC1S and rendered at mips 1 to 5 against a render of the full-resolution texture with many samples per pixel. Padding 2 instead of 4 raised occupancy from 0.27 to 0.51, and came closer to the reference at every mip from 1 to 5, by 4 to 10 % in mean error; the 99th percentile was lower too, but at mip 5 (4 % higher). Neither atlas had black texels to bleed from the gutters. The charts are twice as sharp, which outweighs their narrower gutters.
- **Too many charts:** each chart takes at least a texel and its padding, whatever the scale, so thousands of charts may not fit `--size` with `--padding` around each. The padding then halves until they fit, down to none, with a counted warning (`rebake-padding-reduced`) and the padding used in the report (`atlas.padding`). Charts that don't fit even without padding are an error (`atlas-failed`).
- **Edge texels:** a texel belongs to the triangle whose interior holds its centre, else to the nearest one within 0.75 texel (about half its diagonal), so that the texels bilinear filtering reads along a chart's edge hold the chart's colour. Its sample points outside that triangle are brought onto it.

### 2. Rays from the low-poly surface to the source

Each texel a chart covers is sampled at `--samples` × `--samples` points, evenly spread over it: outputs are often 8 to 30 times smaller than the source, and one sample per texel would alias. For each sample point p on the low-poly surface, with normal n:

- **n is a smooth normal computed from positions,** without creases (`mesh::smoothNormals`, as `simplify --positions-only` writes them), whatever the low-poly model's `NORMAL` holds. Creases would give two ray directions at one edge, and a visible seam in the bake. Blender's bake does the same with its cage ("Selected to Active", cage extrusion).
- **One ray covers both sides:** from p + D·n towards −n, over 2D. Of the source triangles it crosses, only those facing the same way as the low-poly surface count (source normal · n > 0), so the back of a wall or the underside of an overhang is never sampled. The hit nearest p wins.
- **Fallback:** with no hit, the nearest point of the source within D, with the same facing test. MeshLab's "Transfer: Texture to Texture" uses only this closest-point search, which goes wrong in concave places and on thin parts. Here it is a fallback.
- **Miss:** with neither, the sample is dropped. A texel with no sample left is filled by push-pull like the padding. Both are counted.

**D is measured, not asked for.** `rebake` builds the source's spatial index first anyway. It then measures the closest-point distance to the source from the centres of the low-poly triangles (up to 20,000 of them, evenly picked), and takes twice the 99th percentile, at least 10⁻⁵ of the scene's size. That works in file mode, where no chain records the simplification error, and it uses the real distance rather than meshoptimizer's estimate. The report gives D. No option overrides it: one would be added if a model needs it, as a fraction of the scene's size like `simplify --error`.

**The spatial index is meshtinker's own:** a bounding volume hierarchy over clusters of 16 to 64 source triangles, made with meshoptimizer's `meshopt_buildMeshletsSpatial` (clusters for ray tracing), in `common::LargeArray`s. That call runs on one thread, and took 50 s of a 32-million-face source's 85 s: the source's triangles are first sorted into chunks of at least 262,144 neighbours (by the Morton order of their centroid's cell, in a grid of 128 cells along the scene's longest side), and each chunk is clustered on its own thread. The chunks depend on the source alone, so the bake is the same on any number of cores. The hierarchy halves its clusters at the median of their centres along the longest axis, down to leaves of two clusters (`src/commands/rebake/bvh.cpp`). It stays within the heap budget and spills to memory-mapped workspace files beyond, like every per-face working array ([files-and-memory.md](files-and-memory.md)). Embree would be faster, but its index lives on the heap, 1 to 2 GB for a 20-million-face source, and it is a large dependency to download and build. tinybvh's allocators and C++17 support weren't checked. The rays are few: a 1024² atlas at 2×2 samples is 4 million rays. Embree stays the fallback if measurements show the rays dominate the time.

### 3. Sampling the source's images, two at a time

Decoded images are held two at a time ([images.md](images.md#memory-and-threads)), but samples next to each other can land on different source images. So the bake runs in two passes:

1. **Hits:** every sample's hit is recorded in a working array (the source triangle's three vertices, two barycentric weights, and the sample's spacing on the low-poly surface: 24 bytes), with no image decoded. The samples are then sorted by the source image they need.
2. **Colours:** each source image is decoded once, with its mip pyramid (8-bit sRGB, averaged in linear light), and its samples are read from it. The mip level comes from the sample's footprint on the source: its spacing on the low-poly surface, times the source triangle's texture density (the square root of its UV area over its world area), in texels. Reads are trilinear, in linear light, wrapped as the texture's sampler says. Each sample is multiplied by its source material's `baseColorFactor` and by the source's `COLOR_0` if any, and kept as four floats. A texel is the mean of its samples, written as sRGB.

Both passes run on every core: over the covered texels, then over the samples of one image. Decoding an image runs on one thread, and takes much longer than reading its samples: two images are decoded at once, each on its own thread, and the next one starts once the samples of one have been read. The mips are built on every core, and converted back to sRGB through a lookup that gives the same byte as the formula for every float in [0, 1] (checked over all of them), without its `pow`, which took three quarters of an 8k image's time.

### 4. Output

- The low-poly model with `TEXCOORD_0` from the new atlas, its other texture coordinates, `COLOR_0` and `TANGENT` removed, and its `NORMAL` kept (written smooth if missing).
- One material on every primitive, with the baked base color (factor 1). Its alpha mode, double-sidedness, metallic and roughness factors are those of the source material covering most of the source's area. Where source materials differ in alpha mode or sides, a counted warning says so (`rebake-materials-differ`). A source without materials gives a metallic factor of 0.
- Source normal, occlusion, metallic-roughness and emissive textures aren't baked yet: each is a counted warning (`rebake-slot-dropped`). Scans rarely have them.
- The image is a PNG named after the source's stem, with an alpha channel when a source material isn't opaque. A PNG is no lossy round, so `rebake` records none in a chain. The source's own rounds are already in the chain's record.

### Limits

- **KTX2 sources** can't be decoded: run `rebake` before `ktx`, as `uv` is run ([images.md](images.md#formats)).
- **Skinned and morphed meshes,** and animated nodes, have no single surface to sample. They are left out of the source with a counted warning.
- **Source UVs outside [0, 1]** on a `REPEAT` sampler are sampled wrapped, which is what a viewer shows. `KHR_texture_transform` on a source's base color isn't applied (`rebake-texture-transform-ignored`).
- **A low-poly mesh drawn by several nodes** is baked as its first node draws it (`rebake-instances-share-uvs`): its placements would share one set of new UVs.
- **Holes:** a texel whose samples all missed, past the source's edge or over a hole, is filled by push-pull from its neighbours, and counted in `texels.filledByPushPull`.
- **Hollows the low-poly surface covers** bake the colour the scan gave them, often near black where the scanner saw little: the ray from the flattened surface hits the hollow's floor, which faces the same way. On the terrain scan, a dark patch at the foot of a column base at both levels came from such texels in the source (luminance under 70 for every source vertex within 8 mm). Telling a hollow from a dark surface would need occlusion: not attempted.

## In a chain

`rebake` reads two stages: the last one, the low-poly model, and an ancestor, the source. Every stage of a chain stays on disk and never changes, and `stage.json` names each stage's `parent` ([chaining.md](chaining.md#stagejson)).

- **The source is the newest ancestor not yet simplified:** following `parent` from the last stage, the first stage whose `lossy.simplificationError` is absent or 0. That keeps what `weld` and `normals` did before `simplify`, at full resolution. `--source-stage N` picks another one, as `export --stage` does.
- `cli::Command::addSource` gives a transform this second input ([chaining.md](chaining.md#command-kinds)). In file mode it takes `--source` instead. The source's own files follow the [reference rules](../AGENTS.md#command-line-conventions), relative to its own folder: a source whose images live elsewhere needs `--trusted`.

## Options

| Option | Default | |
| --- | --- | --- |
| `--source FILE` | | The detailed model whose textures are baked. Required in file mode. |
| `--source-stage N` | | In a chain, the stage to read the source from, instead of the newest stage before simplification. |
| `--size N` | 2048 | The longest side of the baked texture, in texels. |
| `--samples N` | 2 | Samples per texel along each axis. |
| `--padding N` | 2 | Texels between charts. |

## Report

From a terrain scan tile, baked at 1024 (`--json`, after `format` and `tool`):

```json
{
  "source": {"stage": null, "primitives": 8, "faces": 256474, "images": 8},
  "target": {"primitives": 1, "faces": 3668, "vertices": {"before": 2145, "after": 2679}},
  "atlas": {"size": [876, 1020], "charts": 111, "padding": 2, "occupancy": 0.685},
  "sceneSize": 25.9,
  "maxDistance": 0.00152,
  "texels": {"total": 893520, "covered": 612091, "sampled": 611913, "filledByPushPull": 281607},
  "samples": {"total": 2448364, "hit": 2437389, "fallback": 10068, "missed": 907},
  "hitDistance": {"mean": 0.000141, "p95": 0.000533, "max": 0.00152},
  "seconds": 7.4,
  "files": [{"name": "baked.gltf", "byteSize": 1503}, {"name": "baked.bin", "byteSize": 107736}, {"name": "src.png", "byteSize": 1168816}],
  "diagnostics": []
}
```

- `source.stage` is the source's stage in a chain, `null` in file mode.
- `atlas.occupancy` is the share of texels a chart covers. `texels.sampled` are covered texels that at least one sample found the source for; `filledByPushPull` is every other texel.
- `maxDistance` (D) and `hitDistance` are relative to the scene's size (`sceneSize`, the longest side of the bounding box of the source and the low-poly model together, in world units), as `simplify`'s error is. `hitDistance` measures from each sample point to the point found: along the ray for hits, straight for fallbacks.
- A tiler watching many tiles flags those with a high share of `samples.fallback` or `samples.missed` against `samples.total`, or a `hitDistance.max` close to `maxDistance`.

## Measurements

On the terrain scan's tiles, the low-poly model from `simplify --positions-only --error 0.001`:

| Tile | Source | Low-poly | `--size` | Atlas | Hit, fell back, missed | Time | Heap |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `terrain-tile-b` | 256,474 faces, 8 images | 3,668 faces | 1024 | 876 × 1020, 111 charts, 69 % covered | 99.55 %, 0.41 %, 0.04 % | 7 s | 1.0 GiB |
| `terrain-tile-a` | 32,154,679 faces, 31 images | 55,377 faces | 2048 | 1996 × 1996, 4,112 charts, 62 % covered | 99.59 %, 0.39 %, 0.02 % | 56 s | 1.1 GiB |

On 4 cores, with `--padding 2`. On the large tile, reading the source and building its index takes 13 s, the 10 million samples' rays 23 s, and decoding and sampling the 31 images the rest, about 1.3 s each, two at a time. The heap holds two decoded 8k images and their mips (340 MB each), one of them while it is being decoded, which takes up to twice the image, and the working arrays (256 MiB). Decoding one image at a time, and building the index and the mips on one thread, takes 186 s and 770 MiB on the large tile with `--padding 4`, against 63 s and 1.1 GiB in parallel under the same load: the second image costs about 400 MiB for a third of the time. xatlas's many small charts on a fragmented low-poly surface still leave a third of the atlas empty at padding 2: top-down charts for terrain are planned ([Later](#later)).

On the whole terrain scan, 64 tiles of 1 to 49 million source faces, baked with `simplify --positions-only` at 0.08 m and `--size 512` (Thumb), and at 0.03 m and `--size 1024` (Low), with `--padding 4`:

| Level | Faces, all tiles | Largest tile | Missed samples, worst tile | Median occupancy | Padding reduced |
| --- | --- | --- | --- | --- | --- |
| Thumb | 213,000 | 9,000 | 1.28 % | 0.52 | 3 tiles, to 2 (occupancy 0.30 to 0.39) |
| Low | 1,010,000 | 40,000 | 0.25 % | 0.55 | none |

No tile failed. Renders of the assembled site show no crack between chunks at either level.

## Validation

There is no reference output to compare against, so ctest checks properties (`test/rebake/rebake_test.cpp`, [validation.md](validation.md)):

- **A source whose colour encodes its position** (`bake-terrain`: red along x, green along z, a blue per tile, in four primitives, materials and images): the baked colour at points spread over every triangle of the low-poly surface, read at their new UVs, is that function at the same place, within 10 of 255 for 98 % of them, whatever atlas xatlas made.
- **A thin wall** (`bake-wall`, 0.02 thick, red one side and blue the other, closer together than D, against `bake-wall-low`): each side bakes its own colour.
- **A low-poly edge past the source's edge** (`bake-wall-low` reaches 0.1 past the wall): samples there fall back or miss, the report counts them, and push-pull leaves no black texel.
- **On real models:** `tools/validate.mjs`, renders of source and output (`tools/viewer/`) at the same face count against `simplify` with kept UVs, and Blender's bake ("Selected to Active") of the same pair as an independent reference. The terrain scan's tiles are the first real case.

## Later

- **A normal map** from the same rays: the source's normal in the low-poly's tangent space, with `TANGENT` written from `meshopt_generateTangents` (MikkTSpace-compatible). Without `TANGENT`, three.js derives tangents from screen-space derivatives, which wouldn't match the bake.
- **Top-down charts for terrain:** faces turned up (n · up over a threshold) and visible from above get large orthographic charts along the up axis, with rays along it. The rest get xatlas's charts. Large charts are what keeps mips from bleeding at 512 and 1024.
- **Other slots** (normal, occlusion, metallic-roughness, emissive) baked from the source.
- **`optimize`** choosing `rebake` when `simplify` can't reach a face budget with kept UVs.
