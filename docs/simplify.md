# simplify

Reduces the triangles of every mesh with [meshoptimizer](https://github.com/zeux/meshoptimizer)'s simplifier, until the surface has moved by `--error`, a fraction of the scene's size (the longest side of its bounding box). There is no target face count: each primitive loses what the error allows.

```sh
meshtinker simplify scan.glb simplified.gltf
meshtinker simplify --error 0.0005 work/
```

- **No cracks:** UV seams, and the borders primitives share, are kept, so that tiled scans don't crack ([Borders between primitives](#borders-between-primitives)). `--lock-border` also keeps open borders, for tiles simplified apart ([Open borders](#open-borders)).
- **Noise goes:** disconnected parts smaller than the error, such as floating scan noise, are removed. A primitive that loses every triangle goes too (`primitive-removed`), with the material and images only it used.
- **What's copied:** simplified primitives are written uncompressed. The others are copied, as are points and lines (`points-and-lines-kept`).
- **Speed:** a 44-million-face scan in 4 meshes takes about 70 s at the default error, down to 937,000 faces, with a heap under 5 MB.
- **Positions only:** `--positions-only` merges the whole scene into one surface, without UV seams or materials, and simplifies it far below what kept UVs allow, for [`rebake`](rebake.md) to texture again ([Positions only](#positions-only)).
- **Report:** the error asked for and the largest one reached, the primitives simplified, unchanged, removed and skipped, and primitives, vertices and faces before and after. On a chain, the error reached adds to `lossy.simplificationError`.

## Options

| Option | Default | |
| --- | --- | --- |
| `--error E` | 0.001 | How far the surface may move, as a fraction of the scene's size. |
| `--positions-only` | | Merge every primitive in world space and simplify its surface alone, without UVs or materials, for rebake ([Positions only](#positions-only)). |
| `--lock-border` | | Keep open-border vertices in place, so that tiles simplified apart still meet ([Open borders](#open-borders)). |

`simplify` also takes the [common options](commands.md#common-options).

## How it works

How `meshtinker simplify` reduces a model's triangles, and why. The code is `src/commands/simplify/`, on the shared geometry editing of [gltf-io.md](gltf-io.md#editing).

## What it does

The whole scene is read at once. Every triangle primitive is read as a triangle list (`gltf::readTriangles`: strips and fans become lists with their winding, degenerate triangles from strips are dropped), then simplified on its own with `meshopt_simplifyWithAttributes`, from meshoptimizer 1.2:

- **Error, no target count.** The target index count is 0, so meshoptimizer collapses edges until its error reaches the limit, as far as the limit allows and no further. A primitive that loses nothing is copied as it is. This is the "best effort" mode: no fallback that forces a count, unlike eCorpus's presets, which add a ratio (`optimizeGlb.ts`).
- **Measured on the scene, in world space.** The limit is `--error` × the longest side of the scene's bounding box, through every node that draws each mesh (an instanced node contributes its mesh's bounding box for each instance). It's converted to each mesh's own units by the largest axis scale of the nodes and instances that draw it, the strictest limit, and passed as an absolute distance (`meshopt_SimplifyErrorAbsolute`). meshoptimizer's default would measure each primitive against its own size, so the tiles of one scan would each get a different limit, and glTF-Transform's `simplify`, which eCorpus runs, does so. Skinned meshes are placed by their node, as `inspect` places them.
- **Emptied primitives are removed.** A primitive that would lose every triangle, smaller than the error, is removed at once (`primitive-removed`, counted in `primitives.removed`), and the shared prune takes the mesh, material, textures and images only it used ([gltf-io.md](gltf-io.md#editing)). The node that drew it stays, without its mesh, since nodes can carry other things (lights, extras, children).
- **Positions only.** Normals, texture coordinates and colors don't weigh in the error, as with glTF-Transform's `simplify`. meshoptimizer keeps attribute seams on its own: vertices at the same position with different attributes collapse together or not at all.
- **Small parts go.** Disconnected parts smaller than the error, such as floating scan noise, are removed (`meshopt_SimplifyPrune`): no collapse could keep them at that size, and they make no sense at that level of detail. A primitive made only of such parts loses every triangle, and is removed. The `noise` fixture has a 0.05 and a 0.001 cube beside a 2-unit one: the default error removes the 0.001 cube only. On the 44-million-face scan it removes 16,600 more faces at the default error (936,966 left instead of 953,560).
- **No permissive mode.** Seams are never crossed (`meshopt_SimplifyPermissive` is off).

The output keeps the vertices the simplified triangles use, in the order they first appear (`meshopt_optimizeVertexFetchRemap`), with every attribute and morph target remapped. Simplification only removes vertices: each output vertex is an input vertex, with all its values. Positions and other attributes are written as float32, JOINTS as unsigned bytes or shorts as in the source, and indices as unsigned shorts up to 65,535 vertices. Draco, meshopt and quantized primitives that are simplified are written plain, and the extensions go once nothing uses them ([normalized-profile.md](normalized-profile.md#commands-that-rewrite-geometry)). Compression is left to its own command.

## Borders between primitives

Each primitive is simplified alone, so a border that two primitives share would be collapsed differently on each side and open a crack. Tiled scans have such borders, in two layouts: one mesh in several primitives (up to 634 in the local scans), or one mesh per tile, as the 44-million-face scan writes its 4 UDIM tiles, on nodes without transforms, sharing 10,000 to 77,000 border positions pairwise. Vertices whose exact position the triangles of any other primitive of the scene also use are locked (`vertex_lock`): they stay, and so do the border edges between them. On the 44-million-face scan, every shared position is still shared after simplification.

- Positions compare bit for bit as stored, with −0 as 0, without node transforms: tiles share their borders' values when their nodes have the same transform, which is how exports write them. Only vertices the primitive's triangles use count, so primitives that share one vertex accessor lock only what both draw.
- Two separate meshes that are copies of each other, each with its own copy of the data, share every position, and are locked whole. No local model does this. Locking only positions on open borders would avoid it, for a pass over the edges.
- Finding shared positions sorts every vertex position of the scene: 3 s for the 44-million-face scan's 24.8 million vertices, and 2 s to look each vertex up, against 55 s of simplification.
- Locking costs simplification along the borders. The 44-million-face scan keeps 954,000 faces (before small parts are removed), where it kept 491,000 with its borders between meshes left free to crack.

## Open borders

An open border is an edge that only one triangle of the scene uses: the edge of a scan, a hole in it, or the cut between two tiles that are separate files. By default, meshoptimizer simplifies along open borders and keeps them on themselves: a collapse moves a border vertex only along the border, so the edge keeps its shape within the error, but its vertices change.

Tiles simplified apart, each in its own file or run, therefore no longer meet: each side of a cut drops other vertices. `--lock-border` keeps every open-border vertex where it is (`meshopt_SimplifyLockBorder`), so two tiles cut along the same edge keep the same vertices on it, and meet exactly at any error. It costs faces along the borders, as locking between primitives does: a terrain scan tile of 256,000 faces keeps 6,383 faces at an error of 0.01 with it, and 4,450 without. Tile sets whose levels are hidden by skirts, or that are simplified in one run, don't need it.

Open borders are found by meshoptimizer within each primitive, by position: a UV seam, where two vertices share a position, isn't one.

## Positions only

Kept texture coordinates set a floor under the face count: meshoptimizer never collapses across a UV seam, scans have many, and primitives are locked where they meet. `--positions-only` drops both, for a model whose textures [`rebake`](rebake.md) bakes again onto a new atlas:

- **One surface:** every triangle primitive is placed in world space, through every node and instance that draws it (a mirroring transform reverses its triangles' winding, as a viewer does), and merged into one, welded by position, compared bit for bit. UV seams and borders between primitives disappear, and nothing is locked.
- **Seams welded:** open-border vertices closer than a tenth of the error to another open-border vertex are welded too ([Seams](#seams)).
- **Positions alone:** the surface is simplified with no attributes (`meshopt_simplify`), up to `--error` of the scene's size, as usual. Open borders keep meshoptimizer's handling: collapses along a border stay on it. `--lock-border` keeps them in place.
- **Output:** one mesh with one primitive, on a new node at the root of the scene, with `POSITION` and `NORMAL` only, and no material: the old materials, textures, images and meshes are pruned, and the nodes that drew them stay, empty, as [prune](gltf-io.md#editing) leaves them. The stage looks untextured until `rebake` runs.
- **Normals:** smooth, without creases (`mesh::smoothNormals`): around each vertex, its faces' unit normals weighted by their angle at it, as `normals` weighs them. No crease angle splits the welded vertices: the low-poly surface stays one piece, and its normals are the directions `rebake` casts rays along.
- **Kept as they are:** skinned and morphed primitives, which have no single surface to merge (`skinned-or-morphed-kept`), and points and lines.
- **Report:** besides the usual figures:
  - `sceneSize`: the longest side of the scene's bounding box, in world units.
  - `borders`: the open-border vertices of the merged input once seams are welded, and how far they are from the output's open-border edges (`distance.max` and `distance.p99`, relative to the scene's size, as the error is). Parts removed whole, smaller than the error, don't count. A tiler sizes skirts from `p99`: holes in the scan that close up when simplified are open borders too, and set the maximum.
  - `seams.welded`: the vertices welded across seams.
  - `folded`: output faces whose winding turns them away from the mean of their corners' smooth normals, where the surface folds over itself. A viewer culling back faces shows a hole there; a double-sided material hides it. On the terrain scan's tiles, 0.5 to 1 % of faces at an error of 0.001, and 3 % on `terrain-tile-f` at 0.2 m.

On the terrain scan's tiles, at the error that keeps UVs at 4,450 faces on a 256,000-face tile:

| Tile | Faces | Error | Kept UVs | Positions only | `--lock-border` | Seams welded | Border moved, max and p99 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `terrain-tile-b` | 256,474 | 0.01 | 4,450 | 130 | 1,197 | 712 | 1.7 and 0.9 × the error |
| `terrain-tile-b` | 256,474 | 0.001 | | 3,506 | | 307 | 2.0 and 1.5 × |
| `terrain-tile-e` | 186,699 | 0.001 | | 2,661 | | 0 | 3.2 and 1.2 × |
| `terrain-tile-c` | 578,440 | 0.001 | | 22,177 | | 0 | 2.5 and 1.3 × |
| `terrain-tile-f` | 3,666,789 | 0.001 | | 26,325 | | 2,970 | 1.6 and 1.0 × |
| `terrain-tile-a` | 32,154,679 | 0.001 | | 52,229 | | 36,129 | 7.1 and 0.9 × |

The 32-million-face tile takes 64 s, with a heap of 263 MiB (the working arrays' budget). Merging needs the whole scene's positions and triangles at once, in working arrays, and the border measure sorts the merged surface's edges.

### Seams

Scans cut into chunks often give each chunk its own vertices along the cuts, at positions that differ in their last bits, so the bit-for-bit weld doesn't join them: each side of such a seam is an open border. Simplified without locks, each side moves on its own, and cracks open, where the background shows through. On `terrain-tile-f`, 3,000 seam vertices are 0.1 to 0.5 mm from their partners; at an error of 0.2 m, the simplified tile has five open borders, four of them cracks along seams 2.4 to 36 m long, where it should have one, its outline.

So open-border vertices within a tenth of the error of each other are welded, before simplifying: the lowest index takes the others' place, through any chain of them, and triangles left with a repeated vertex go. A tenth of the error moves nothing visibly at that error, and is far above the gaps seams have (on `terrain-tile-f`, any tolerance from 0.5 to 3 mm welds the same vertices). After it, the tiles checked (`terrain-tile-a`, `-b`, `-e` and `-f`, at 0.06 to 0.2 m) each have one open border, their outline. Only open-border vertices are candidates, so the weld can't pinch the surface's interior. `--lock-border` then keeps only the real borders: on `terrain-tile-f` at 0.08 m, 9,444 faces, where locking the seams too kept 15,539.

## Triangle soups

A primitive whose triangles share no vertices, three per triangle, gives meshoptimizer no edges to collapse: every edge is a border. Some local scans are written this way: the 634-primitive scan (2.0 million vertices for 672,000 faces) loses 3 % of its faces at the default error, and `cave-b` (4.7 million faces in 166 non-indexed primitives) 0.03 %. Run `weld` first, as eCorpus runs glTF-Transform's `weld`: on four soups, `simplify` then keeps 2.5 to 12 % of the faces, where it removed almost none ([weld.md](weld.md#results)). The campus scan doesn't merge until its flat normals are made smooth.

## How far the error is from the distance

meshoptimizer's error is a quadric estimate: the distance from the moved vertices to the planes of the triangles they collapsed from. It isn't a bound on the distance from the input surface to the output. On the `scan-tiles` fixture, the farthest input vertex is 1.5 times the error away from the output at 0.001, and 2.1 times at 0.01 (`test/simplify/simplify_test.cpp`). The report's `error.achieved` is meshoptimizer's figure, relative to the scene's size.

## Memory

The scene's primitives are read at once, into `common::LargeArray`s, to find their shared borders and the scene's size. Simplified primitives stay in memory until the model is written. Both go on the heap only while all working arrays hold 256 MiB, and in scratch blocks beyond, and meshoptimizer's own allocations share that budget (`gltf::MeshoptMemory`). On the 44-million-face scan the heap peaks at 256 MiB, in 55 s on an SSD (50 s with no budget, 59 s with a 4 MiB one, [experiments/heap-budget-results.md](experiments/heap-budget-results.md)). The workspace holds the whole scene decoded to float32, and the simplified primitives until the write.
