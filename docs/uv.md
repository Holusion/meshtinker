# uv

Packs the UV charts of each material tighter, and bakes its textures into the new layout, so that fewer texels are wasted: [`inspect`](inspect.md)'s texture occupancy is the measure.

```sh
meshtinker uv scan.glb packed.gltf
meshtinker uv work/
```

- **No resampling:** charts are only moved, by whole texels, so baking copies texels. Only texture coordinates change, and no vertex is added. Materials that share images are packed together, and a material's images share one layout.
- **Alike materials share images:** materials whose textures differ only by their images are packed into shared images, pages of at most `--max-size` or 4096 texels a side. The materials stay as they are; [`dedup`](dedup.md) then merges those equal but for their name ([Merging](#merging)).
- **PNG out:** the baked images are PNG. Run `ktx` or `avif` after `uv`.
- **Left as they are:** materials whose images wouldn't lose 10 % of their texels, and with a warning, materials `uv` can't repack, such as those with KTX2, WebP or AVIF images or a texture transform ([Left as they are](#left-as-they-are)).
- **Report:** per group of materials, its status, charts, image sizes, texels and occupancy before and after, and the time, then the pages. On a chain, a PNG adds no lossy round.

## Options

| Option | Default | |
| --- | --- | --- |
| `--max-size N` |  | Scale down baked images whose longest side is over N texels, keeping their aspect ratio. |

`uv` also takes the [common options](commands.md#common-options).

## How it works

`meshtinker uv` packs the UV charts of each material more tightly and bakes the material's textures into the new layout, so that fewer texels are wasted. `inspect` measures the waste as texture occupancy ([inspect.md](inspect.md)). Decoding, resizing, memory and threads are shared with other commands and described in [images.md](images.md). The prototype is `../mesh-pipeline/src/objatlas`, which re-charts one tile with [xatlas](https://github.com/jpcy/xatlas) and resamples its textures.

```bash
meshtinker uv in.gltf out/
meshtinker uv in.gltf out/ --max-size 4096
```

## Order in a pipeline

`uv` runs before `ktx`. It doesn't decode KTX2: a material with a KTX2 texture is left as it is, with the warning `image-already-compressed`, whose message says to run `uv` first ([images.md](images.md#formats)). WebP and AVIF images are baked like PNG and JPEG where the build decodes them; a texture whose only source is a WebP or AVIF extension is left as it is (`image-format-unsupported`). `uv` runs best after `simplify`, on a mesh that xatlas packs in reasonable time ([Time and memory](#time-and-memory)).

## Repack, don't re-chart

`uv` keeps the existing charts and only moves them:

1. A chart is a set of triangles connected in UV space. xatlas finds them (`AddUvMesh`, `ComputeCharts`) by flood-filling triangles that share a UV value, so a triangle soup, whose triangles share no vertex, still makes charts of connected UVs, and every vertex is in one chart.
2. xatlas packs the charts (`PackCharts`) in texels of the group's largest image ("fine texels", `texelsPerUnit` 1), keeping their scale.
3. Each chart's move is rounded to whole texels of every image of the group: a multiple of each image's divisor, the number of fine texels in one of its texels. Baking is then a copy of texels, with no interpolation: no blur, no loss. ctest samples the old textures at the old UVs and the new ones at the new UVs at points inside every triangle, and finds the same values.

xatlas stretches each chart until its extents are whole texels ("Scale the charts to use the entire texel area available", in `PackCharts`), which no option turns off. Without block alignment the stretch is under a texel, so `uv` takes xatlas's placement and moves each chart unstretched, by the move of its minimum corner. The chart then stays within 1.5 texels of the room xatlas gave it, which the padding absorbs. Block alignment is off: it would stretch charts by up to 4 texels.

Charting again from 3D (xatlas `Generate`, as objatlas does) changes every texel, through a resample. Meshes without UVs are out of scope: they have no texture to keep. For very fragmented charts it may become a later optimization, if measurements show it gains enough over repacking.

Repacking changes only `TEXCOORD_n` values: no vertex is added and positions don't move. The rewritten primitives are written uncompressed, every attribute as float (`gltf::addPlainGeometry`), as for any geometry rewrite ([normalized-profile.md](normalized-profile.md#commands-that-rewrite-geometry)). Triangles that have no area in UV space, which xatlas leaves out of every chart, move with a chart that has one of their UVs, else with a chart of another of their vertices. The rest, isolated, each sample one point or line of the source: they move with the chart of the placed vertex nearest their centroid, which keeps those texels when the point is in or near that chart. On the local scans they are 3 to 146 triangles in a model, of 145,000 to a million vertices; above 1,000 in a group, whose brute-force search would be slow, the group is left as it is (`uv-unplaced-vertices`). Vertices no triangle uses keep their UVs.

## Groups

- One atlas per material: every primitive using the material is packed together, across meshes. Instanced meshes are packed once.
- Materials that share an image are packed together, so that the shared image gets one layout.
- Groups whose textures are alike are packed together too, into pages ([Merging](#merging)). The material list doesn't change: materials differ in factors, alpha mode and double-sidedness, and only [`dedup`](dedup.md) merges those that turn out equal.

Each slot of the material (base color, normal, ORM, emissive...) is baked with the same layout. Slots of different sizes keep their ratio: a 4k normal map under an 8k base color gives an atlas half the size of the base color's. That needs each image to be a whole fraction of the largest in both directions, and at most 4 times smaller, since moves are rounded to multiples of that ratio: a group whose images aren't is left as it is (`uv-image-sizes`). Small images (up to 256²) whose texels are all within 4 levels of each other, such as the flat 16² metallic-roughness map of a scan whose other maps are 2k and 4k, read the same at any UV: they keep their file and stay out of the layout. JPEG noise on such flat images reaches 3 levels on the local scans.

## Atlas size

- The atlas keeps the source's texel density, so its size follows from the charts' area.
- Charts get xatlas's bilinear border and a padding of 3 texels of the smallest image, and the atlas a margin of 2 such texels on every side: xatlas places some charts against its edge. At padding 3, ctest's sampled comparison finds every triangle's texels intact. Around each triangle, the texels within 1.5 texels of it are copied, since bilinear filtering at a point of the triangle reads texels up to √2 away. The rest is filled by push-pull from the copied texels, as objatlas does, so that mipmaps don't mix neighbouring charts with black.
- Each side is rounded up to a multiple of 4, ready for `ktx`.
- A group whose images wouldn't lose at least 10 % of their texels is left as it is, images and UVs untouched (`no-gain` in the report, without a warning).
- `--max-size N` then scales the baked images down if needed ([images.md](images.md#resizing)), which resamples them.

The baked images are PNG, at a fast compression level ([images.md](images.md#writing)), named after their source: `wall.jpg` becomes `wall.png`, and `wall.png` becomes `wall_1.png`. A PNG is no lossy round, so `uv` records none in a chain.

## Merging

Groups of materials whose textures are alike share their images: their charts are packed together into one layout, a page, baked into one image per slot, and each material's textures point at the page's images. Fewer images is the point: viewers that count images per model (eCorpus) see one, and once primitives sharing a material are joined, one draw call per page. Merging needs no texel gain of its own.

- **Alike:** the same texture coordinate set and, image for image, the same slots, the same sampler (filters and wraps), the same alpha use (a base color samples alpha unless its material is `OPAQUE`), and the same ratio to the group's largest image. Small uniform images stay out, as in any layout ([Groups](#groups)). Images of different sizes merge: each chart keeps the texels of its own image, copied unscaled, so charts from a 4k image take a quarter of the area the same charts from an 8k image would.
- **The cap:** a page's sides are at most `--max-size` texels, or 4096 without it: phones often go no further (the many-textures experiment, question 4, on the `texel-heavy-experiment` branch). A group whose atlas alone is over the cap stays apart (`notMerged: over-cap`), so that merging never makes the texture step shrink what it would have left whole.
  - **Known limitation, for scans split across several textures:** groups that stay apart are each scaled down on their own by a later `--max-size`, so neighbouring charts of one surface can end at different densities, which shows as a jump in sharpness along their borders. On terrain tiles of 8k sources, most groups' atlases are over 4096 alone. A large cap avoids it: `uv --max-size 16384` merges every group of such a tile into one page (two tiles: one page of about 9,000 to 10,000 texels a side, 27 to 32 s, under 1 GiB of heap), which one uniform scale then brings down before `ktx`.
- **Pages:** the alike groups are spread over as few pages as fit within the cap, largest first into the page holding least so far. A material is never split across pages, and a page of one group is that group alone. Each page is filled one of two ways, whichever gives the smaller page within the cap:
  - **Blocks:** each group's own layout as one rectangle, its repacked atlas or its charts where they are, cropped, whichever is smaller, placed side by side by a skyline packer (Jukka Jylänki, "A Thousand Ways to Pack the Bin"). This keeps atlases that are tight already: on the campus scan, whose 384 groups of 628 gain nothing from repacking, packing their charts again left 48 % more texels than the groups apart, and xatlas's placement of the rectangles 9 % more than the skyline's.
  - **Charts:** every chart of the page's groups packed afresh by xatlas, as one group's are. This fills the gaps that large blocks leave: on a terrain scan tile of 31 groups, blocks averaging 1,800 texels a side left 17 % more texels than the groups apart, and the charts 5 % fewer.
- **Page sizes:** each page is sized to what it holds. They all get the size of the largest when that adds at most 5 % to their texels, so that a later `ktx --max-size` or `avif --max-size` scales them alike. Pages that fill the cap differ little anyway, being balanced.
- **No more texels:** the groups merge only when their pages hold at most 5 % more texels than they would apart (their repacked atlas, or their images as they are when repacking gains under 10 %). Otherwise they stay apart (`notMerged: more-texels`). Pages sized to their content don't repeat the experiment's prototype, whose fixed-size pages held 19 % more texels.
- **Copies only:** a page is baked as any layout is, by whole-texel moves, and ctest's sampled comparison holds on it.
- **No option:** merging only copies texels, and these rules leave apart the groups for which it would cost texels or detail. Whether one ETC1S codebook per page costs detail close up, as the experiment's prototype suggested, is still to be measured; the fix would belong to `ktx`. A hidden `--no-merge` keeps every group apart, for measurements.

A page's image is named after its first group's image, as any baked image is: `tile-a.png` becomes `tile-a_1.png`.

| Model | Groups | Without merging | Merged | Time, heap |
| --- | --- | --- | --- | --- |
| Campus scan (`collection-32`), 634 materials of 512² and less | 628 alike | 634 images, 56.1 M texels | 10 images (4 pages of about 3,600 × 3,700), 49.5 M texels | 31 s → 49 s |
| Terrain scan tile A, 32 M faces, 31 materials on 8k JPEGs | 31 alike | 31 images, 97.7 M texels | 6 pages of about 3,700 × 3,700, 83.2 M texels | 321 s, 1.4 GiB → 262 s, 2.2 GiB |
| Terrain scan tile B, 256,000 faces, 8 materials | 6 alike, 2 over the cap | 8 images, 30.5 M texels in the 6 | 4 images (2 pages), 26.1 M texels in the pages | 23 s |

Merging costs heap: groups that have alike groups keep their UV meshes until their pages are planned, and packing a page's charts afresh holds xatlas's records for all of them at once (about 65 bytes a face, [Time and memory](#time-and-memory)). It costs time where the pages are baked from many groups that repacking alone would have left as they are: the campus scan's 384 groups that gain nothing are baked into pages too.

## Normal maps and rotation

Rotating or mirroring a chart turns its tangent space, which makes a tangent-space normal map and any `TANGENT` attribute wrong. Charts are never rotated (xatlas `rotateCharts` and `rotateChartsToAxis` off), nor mirrored, which xatlas doesn't do anyway. Rotation by 90° steps would keep baking a copy of texels for materials without a normal map, and rotating each chart's normals with it, and recomputing `TANGENT`, would allow it with one. Both can come later if measurements show they are worth the code.

## Left as they are

Each of these is a counted warning, and the material is left as it is:

- a texture on another texture coordinate set than the material's others (`uv-mixed-texcoords`);
- `KHR_texture_transform` (`uv-texture-transform`);
- UVs outside [0, 1] on a `REPEAT` or `MIRRORED_REPEAT` sampler, which is tiling on purpose (`uv-texture-repeats`);
- morph targets with `TEXCOORD_n` deltas (`uv-morphed-texcoords`);
- images it can't decode: KTX2 (`image-already-compressed`, run `uv` before `ktx`), textures whose only source is a WebP or AVIF extension, and formats the build doesn't decode (`image-format-unsupported`), and corrupt ones (`image-decode-failed`) ([images.md](images.md#formats));
- images that aren't whole multiples of each other in size (`uv-image-sizes`);
- points, lines, or a primitive without the texture coordinate set its material uses (`uv-unreadable-geometry`);
- a UV mesh xatlas refuses, or vertices left in no chart (`uv-pack-failed`, `uv-unplaced-vertices`).

## Time and memory

xatlas keeps the whole UV mesh of a group on the heap, plus its own per-vertex and per-chart records. This falls under the memory policy of [images.md](images.md#memory-and-threads): low where easy, with the cost measured and documented. The settings come from measuring, on the corpus, how the texels saved grow with packing effort (`tools/experiments/uv/measure.py`, rows in [experiments/uv-collection.csv](experiments/uv-collection.csv)):

| Setting | Groups repacked (of 710, 56 models) | Texels saved | Time, all models | Slowest model |
| --- | --- | --- | --- | --- |
| padding 3 (default) | 257 | 5.9 % | 426 s | 38 s, 860 MiB |
| padding 2 | 300 | 5.5 % | 386 s | 28 s |
| brute-force placement | not run on the collection | | | 361 s instead of 5 s on a 64-chart 4k scan; over 10 minutes instead of 1.4 s on a 1,287-chart one |

- **Placement:** xatlas's default random placement. Brute force is 75 to over 400 times slower, which no gain justifies.
- **Padding:** 3, the smallest that ctest's sampled comparison finds safe. Padding 2 repacks a few more groups but isn't checked.
- **Who gains:** 13 of the 55 single-scan models gain 10 % or more (12 % to 61 %); the median is 4 %, and a quarter would grow, their atlases already tight. The 634-material campus scan repacks 244 of its groups and saves 18 % of its texels. The 10 % threshold stays as the default: 13 more models gain between 5 and 10 %, which a lower threshold would repack for a small saving each.
- **Size:** no size makes `uv` too slow on the corpus: the 44-million-face scan takes 40 s and peaks at 2.9 GB (about 65 bytes a face, mostly xatlas's), and its 4k atlas wouldn't gain. `optimize` doesn't need to skip `uv` by size up to there; memory is what grows, and it can skip `uv` when the faces times 65 bytes don't fit.
- Charts don't decide the time: 140,000 charts pack in 18 s. Decoding, baking and writing 8k images do.

## Report

Per group: its materials, status (`repacked`, `merged`, `no-gain`, or `skipped` with the warning's code as `reason`), primitives, charts, each image's size before and after with its output's name, texels before and after (for `no-gain`, the atlas it would have had; for `merged`, 0, the page counting them), occupancy before and after (the texels the charts cover, over all texels), and the time. A merged group has its `page`, and a group that had alike groups but stayed apart has `notMerged` (`over-cap`, `more-texels`).

Per page (`pages`): its groups (indices among `groups`), charts, images (output name and size), texels before, apart (what its groups would have had apart) and after, occupancy before and after, and the time. Totals over the scene (groups, repacked, merged, pages, texels before and after), then the files written.

## Validation

There's no reference output to compare against ([validation.md](validation.md)). ctest (`test/uv/uv_test.cpp`):

- **Sampled comparison**, as objatlas measures it: at 8 random points in every triangle, the source texture at the old UV against the new texture at the new UV, with bilinear filtering, on `scan-tiles`, `scan-meshes`, `atlas`, `occupancy`, `udim` and `merge`. The largest difference must be under 0.01 of 255: whole-texel moves read the same texels under the same weights.
- The `atlas` fixture: three charts spread over a 128×128 base color and a 64×64 normal map, and a second material sharing the base color, packed together, with the images' 2:1 ratio kept.
- Merging, on the `merge` fixture: six tiles alike but for their images, two of them on images twice the others' size, share one page and pass the sampled comparison; a `BLEND` material and one with a nearest sampler stay apart; with `--max-size 64`, the tiles, whose blocks are over 64, stay apart (`over-cap`). The `udim` fixture's three tiles (base color and normal map each) merge into one page with two images.
- What is left as it is, on `occupancy` (texture transform, tiling, two texture coordinate sets, an image already full) and `alt-sources` (KTX2, WebP).
- `--max-size`.
- In a chain (`test/commands/chain_test.cpp`): a stage with no lossy round, then `ktx`, then `uv` warning on the KTX2 images.

On other models: `node tools/validate.mjs OUT --against IN`, `inspect` occupancy before and after, and `tools/experiments/uv/measure.py` for texels, time and memory.
