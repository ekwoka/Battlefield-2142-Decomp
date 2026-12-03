# Ray-traced AO (`enhanced.rtao`) and BMA: a proof of concept

Software ray tracing in the Enhanced renderer: a BVH of the level's static
geometry, traversed in compute shaders (GLSL, compiled to SPIR-V for Vulkan
and to MSL for Metal), used for one effect only, the ambient occlusion. It
replaces GTAO when it is on and never runs alongside it. BMA (Chen, Xie and
Yuan, "BMA: accelerating ray tracing with a BVH map", MDPI Computers 15(6):363)
is implemented as an experimental option on top, exact only in the game;
the paper's approximate mode stays in the benchmark and the tests.

Nothing here touches the simulation, physics, hit detection or Retail. Every
part is behind `enhanced.enabled`, `enhanced.ssao` and `enhanced.rtao`, all of
which Retail leaves off; with any of them off nothing is built, allocated or
dispatched (`LevelRenderer::rtaoBytes()` is 0, which a test checks). One
part is shared and does run without it: `RtHalfRes` (the half-size
downsample and depth- and normal-aware upsample) also carries half-size GTAO,
`enhanced.gtaoResolutionScale`, which is 0.5 by default.

## Options

`enhanced.rtao` is the one switch. Turned on, it brings the rest at their
defaults, the set measured as the best trade (below): half size, the
adaptive history by motion vectors, vehicles and soldiers occluding on a
coarser LOD and culled, the ghost guard, one ray, no BMA. Each setting
only acts with `enhanced.rtao`, so off nothing changes; each stays for
comparing (`measure.sh` sets them all per mode).

| Option | Default | What it does |
|---|---|---|
| `enhanced.rtao` | 0 | With `enhanced.ssao 1`: ray-traced AO in place of GTAO, with the settings below. |
| `enhanced.rtaoRays` | 1 | AO rays per pixel, 1 to 16. 1 is the target: the denoiser does the rest. |
| `enhanced.rtaoResolutionScale` | 0.5 | 1: RTAO at the full size. 0.5: traced and denoised at half size each way (960×540 at 1080p), then upsampled by depth and normal. Other values snap to the nearer. |
| `enhanced.rtaoBma` | 0 | 0: plain traversal. 1: BMA, exact (same image), experimental. The approximate mode loses occluders and is not offered in the game (`rtbench` only). |
| `enhanced.rtaoHistory` | 1 | 0: the denoiser's history as before. 1: the adaptive history (below). |
| `enhanced.rtaoMotion` | 1 | 0: the history reprojected by the camera. 1: by the motion vectors (below). |
| `enhanced.rtaoDynamic` | 1 | 0: only static geometry occludes. 1: moving rigid meshes occlude too (vehicles and their turrets by part, Titans, a round's placed objects), in a second TLAS refitted each frame (below). |
| `enhanced.rtaoSkinned` | 1 | With `enhanced.rtaoDynamic 1`: 0: soldiers don't occlude. 1: they do, each a BLAS skinned and refitted on the GPU each frame over its model's tree (below). |
| `enhanced.rtaoCull` | 1 | With `enhanced.rtaoSkinned 1`: 0: every soldier skinned. 1: a soldier none of whose AO rays could reach a surface in view is not skinned or refitted that frame (below); the AO is the same. |
| `enhanced.rtaoSkinnedLod` | 1 | With `enhanced.rtaoSkinned 1`: 0: each soldier traced on the LOD it is drawn with. 1 to 4: that many LODs coarser (the model's last at most), with its hits nearer than the coarse LOD's distance off the drawn one ignored (below). |
| `enhanced.rtaoGhost` | 1 | 0: the history as before. 1: the local history (below): where a moving occluder left, the history is pulled toward this frame's rays and believed for few frames, there alone. |

Where it stands:

| What | Decision |
|---|---|
| RTAO | Keep optimising. |
| Exact BMA for AO | Experimental, off by default. |
| Approximate BMA for AO | Not in the game renderer; `rtbench` and tests only. |
| BMA for sun shadows | Research separately. |
| BMA for reflections | Research separately. |

## How it works

| File | What it holds |
|---|---|
| `RtScene.h/.cpp` | The two-level BVH: one bottom level (BLAS) per mesh, shared, and a top level (TLAS) over the instances. Binned SAH, depth capped at 48 so the 64-entry stack never overflows, 32-byte nodes, 48-byte triangles, 64-byte instances. The terrain as a heightfield, walked cell by cell. The CPU reference traversal (closest hit, any hit, the steps it took). |
| `RtAo.h/.cpp`, `RtBlueNoise.cpp` | The AO on the CPU, as the shader does it: spatiotemporal blue noise (two 64×64 void-and-cluster masks, shifted by an R2 sequence each frame), cosine-weighted rays, the closest hit weighted by distance (1 − (t/R)²), an origin offset that grows with the pixel's footprint and grazing angle. GTAO ported from `gtao.frag` for comparison, SSIM and PSNR. `bluenoise.py` makes the masks. |
| `RtBma.h/.cpp` | BMA: 8×8 tiles, each sampled with one ray to find the subtree most of its rays end in (3×3 neighbourhood, threshold 0.85). Exact mode traverses that subtree first, then the rest of the tree with the subtree skipped and the ray shortened to the hit found. Approximate mode traverses the subtree only. |
| `RtGpu.h/.cpp` | The GPU side: buffers, the compute pipelines and dispatch. `rtao.comp` traces; `rtao_temporal.comp` and `rtao_atrous.comp` denoise; `bma_sample.comp` and `bma_map.comp` are created the first time BMA is on and kept; its buffers are released when it goes off. Every buffer creation, map, acquire and copy is checked; a failure releases what was made and the renderer falls back to GTAO. |
| `RtLevel.h/.cpp` | A level's input: static meshes re-read from their files (opaque materials, the LOD as drawn) and the primary heightmap as a heightfield (no triangles). |
| `../LevelRendererRt.cpp` | The renderer's side: when to build, what counts as static, the dispatch into the AO blur GTAO uses. |
| `RtTestScenes.h/.cpp`, `rtbench.cpp` | Synthetic scenes (a city block, a corridor) and the benchmark. |

What occludes: static meshes where they stood when the BVH was built, and the
terrain at up to 1025×1025 samples (4 MB of heights, against about 2M
triangles as a mesh). What doesn't: vehicles, soldiers, the Titans' hulls,
debris and a round's placed templates, since they move and the PoC doesn't
refit.

When it is rebuilt: a signature over the static instances (each one's mesh
and world matrix) is compared every frame; when it changes and then holds
for 30 frames (a building destroyed, objects streaming in), the TLAS is
rebuilt. Meshes already seen keep their BLAS, so only new meshes are read
and built. The game logs each build: `enhanced.rtao: N static instances
(M meshes, K read now, U unread), terrain WxH: X triangles, Y MB, Z ms`.

The commander view and other overhead views turn the AO off for their
frames only; RTAO keeps its buffers and its history and starts again where
it was.

### One ray a pixel, and the denoiser

Each frame traces one ray a pixel into a scratch target. Then:

1. Temporal accumulation (`rtao_temporal.comp`): the pixel's position is
   reprojected into the previous frame's view (with TAA's jitter); four
   bilinear taps of the history are kept where their depth is within 5%,
   and blended with a weight of 1/(n+1) up to 32 frames, then a running
   average. A disocclusion or a camera cut starts the pixel again.
2. Two passes of an edge-aware à-trous filter (`rtao_atrous.comp`), 5×5 B3
   at steps 1 and 2, weighted by plane distance and normal (n·n')³².
3. The 4×4 blur GTAO uses.

The adaptive history (`enhanced.rtaoHistory 1`) changes step 1 only, and
reads nothing more than it did:

- A history tap counts only if last frame's point lies on this pixel's
  plane (within 2% of the depth along its normal), so a surface at the
  same depth across a crease, or a thin object in front of a wall, doesn't
  hand its AO over. A plane test, not a normal comparison: the G-buffer's
  normals come from the depth and swing at creases from frame to frame,
  and comparing them reset 1 to 3% of the pixels a frame while walking and
  tripled the flicker.
- Where only part of the four taps count (an edge coming into view, a
  silhouette), the history is believed for fewer frames, from 4 when one
  barely counts to 32 when all do.
- A camera cut (the eye moving over 10 m, or turning over 60°, in a frame)
  starts the history over. The old history kept the taps whose depth
  happened to agree across the cut, and carried the other view's AO.

### Motion vectors (`enhanced.rtaoMotion 1`)

The history follows the Enhanced renderer's own motion vectors, the ones
TAA reads (`m_enh.motion`, RG16F: this frame's uv less last frame's, both
without the jitter). The G-buffer pass writes the camera's motion for every
pixel and `motion.vert` draws the moving meshes over it with this frame's
and last frame's placements, bones included, so a vehicle's movement and
turning and a soldier's animation are in it. With `enhanced.rtaoMotion 1`
they're drawn whenever RTAO runs, TAA or not; with TAA off, the
first-person overlay's flag isn't drawn, so the weapon reprojects by the
camera as before.

In `rtao_temporal.comp`, step 1 above takes last frame's position from the
motion vector at the full-size pixel this texel stands for (`2x, 2y` at
half size), less this frame's jitter and plus last frame's, converted to
this grid's texels. The rest is unchanged, with two differences where the
vector disagrees with the camera's by more than a quarter texel, i.e. on a
moving mesh:

- The depth test still compares last frame's depth with the camera's
  reprojection of this pixel: the vectors are 2D, so a mesh moving along
  the view by more than 5% of its distance a frame starts over (noise, not
  a ghost). The adaptive history's plane test is skipped there for the same
  reason.
- Its history is believed for 8 frames at most, so the AO the mesh carries
  catches up with where it is.

A camera cut, or a frame without last frame's view, reprojects nothing, as
before. Nothing more on the GPU: the vectors exist already; the history
reads one texel more a pixel.

What it does and doesn't do: with `enhanced.rtaoDynamic 0` the BVH holds static geometry,
so a moving mesh receives AO from the level and casts none (with
`enhanced.rtaoDynamic 1`, below, rigid ones cast too), and the gain is
on the mesh itself (`RayTracing_GpuMotionVectors`: a ball rolling 12 cm a
frame in front of a still camera, 200×112, against 256 rays, its pixels'
mean error 0.033 by the camera, 0.019 by the vectors; the rest of the
image the same). The main point is the next steps: a dynamic BLAS/TLAS
refits from the same placements (`Instance::world` and `previousWorld`,
the parts and the poses) the motion pass draws from, so an occluder that
moves and the AO it casts on what stays put both reproject right, and
later RT effects can read the same vectors.

### Ghosts (`enhanced.rtaoGhost 1`)

An occluder that drives off, is destroyed or runs past leaves its shade on
what holds still for as long as the history lasts: once full, a new frame
weighs 1/32, so about 1.2 s to 90% at 60 fps. Resetting the history
wherever something moves would bring back the one-ray noise over the
whole frame; the local history changes it only where the AO changed, and
reads nothing but what the temporal pass already has: no more rays, no
more passes.

In `rtao_temporal.comp`, beside the slow history (the AO, up to 32
frames), the texel keeps a fast one in its spare channel: the mean of this
frame's rays over the 3×3 texels at the pixel's depth, averaged over 2
frames. One frame of nine one-ray texels is noise; two frames of them tell
a change from chance. Each frame the slow history's mean over the same 3×3
(reprojected) is compared with the fast one, so both blur alike and a
static AO gradient (a corner, a contact shade) is no news. A fast history
of AO in [0, 1] strays from its mean m by at most `sqrt(m (1 - m) / n ·
a / (2 - a))` (n texels, a its weight a frame); past 3 of those and 0.01:

- the pixel's own history moves toward the fast one by the excess, and
- is believed for 1 frame; between half that reach and the reach, for
  fewer frames the further off it is (32 at half, 1 at the reach).

Everywhere else the history is untouched. Measured on lavapipe
(`RayTracing_GpuGhosting`, 160×96, 1 ray, the adaptive history, by the
camera): per 8×8 tile over the pixels that hold still and whose AO the
occluders changed by 0.15 or more, the frames after the 64-ray reference
has settled until the denoised AO is within 10% and 5% of the change of
its own settled value (median / 90th percentile of the tiles):

| Scenario | Tiles | 90%, off | 90%, on | 95%, off | 95%, on |
| --- | --- | --- | --- | --- | --- |
| A vehicle drives off (0.3 m a frame) | 26 | 43 / 71 | 5 / 6 | 63 / 91 | 10 / 13 |
| A vehicle is destroyed (gone in a frame) | 6 | 48+ / 48+ | 6 / 8 | 48+ / 48+ | 9 / 15 |
| A soldier runs along a wall (0.12 m a frame) | 23 | 23 / 31 | 5 / 23 | 43 / 51 | 14 / 45 |
| Two vehicles and a soldier cross | 21 | 33 / 47 | 4 / 8 | 48 / 69 | 7 / 17 |

(48+: not within 48 frames, the end of the run.) What holds still: the
city block converged, against 256 rays, SSIM 0.9499 off and 0.9497 on;
panning 3 cm a frame 0.8909 and 0.9069 (the parts coming into view catch
up sooner); frame to frame, a pixel's mean AO change 0.0004 and 0.0006 (in
the scenarios' untouched pixels 0.0003 and 0.0004). The extra rays: none.
Its cost is 18 texture reads a pixel in the temporal pass; `rtbench --gpu`
times it as the rows ghost and ghost/2 against mv and mv/2 (lavapipe's
times are no guide).

The soldier's worst tiles are where the shade was faint (a 0.15 change
near the floor): the fast history's spread is widest at mid-grey, so a
small change there is told from chance late, and the slow history then
catches up at its own pace.

### Moving objects (`enhanced.rtaoDynamic 1`)

The first stage of a dynamic BVH, for rigid geometry only. The scene keeps
three things apart, each updated its own way:

| Geometry | How it's updated |
|---|---|
| Buildings, terrain, statics | The static TLAS and its BLASes, built once (as before) |
| Vehicles, Titans, a round's placed objects | Their BLASes kept in the scene; each frame only their instances and a second TLAS over them |
| Turrets, guns, moving parts | Their own BLAS per part (`BlendIndices`' first byte, as the bundled mesh shader poses them) |
| Soldiers (skinned) | `enhanced.rtaoSkinned 1`: the model's tree built once, each soldier's BLAS skinned and refitted on the GPU (below) |
| Destroyed or hidden | Left out of the moving TLAS that frame |

- `Scene::Builder::addBlas(blas, keep)` packs a BLAS no static instance
  places, and `reserveDynamic(capacity)` leaves room (2·capacity nodes and
  capacity instances, 4096 in the game) after the static data.
- `DynamicTlas::update` (`RtScene.h`) writes the moving objects' instances
  and tree into that room: refitted (boxes grown from the instances up)
  when the same meshes come in the same order, built afresh when the set
  changes or the refitted tree's SAH cost passes 1.5× its cost when built.
- `RtGpu::updateDynamic` uploads only the room's used nodes and instances
  (32 B a node, 64 B an instance), in a copy pass on the frame's command
  buffer; the static data is never uploaded again.
- The shaders (`rt_trace.glsl`) walk the static TLAS, then the moving one
  (`moving` in the uniforms: count, root, first instance). BMA maps tiles
  in the static TLAS only: its exact pass searches the moving objects
  whole, and a hit on one records no path.
- `LevelRenderer::placeRtDynamic` gathers the instances each frame: not
  hidden, not debris or skinned, with the LOD drawn this frame. Each
  instance is keyed by its object and part, not its mesh, so a LOD change
  refits rather than rebuilds. A geometry's file is read once, all its
  LODs and parts together; a newly read one (a vehicle seen for the first
  time) rebuilds the scene once none has come for 30 frames, and is left
  out until then. The denoiser's history survives that rebuild; switching
  the option, or a static change, starts it over. Switching it off frees
  the room, the BLASes and the meshes read for it, on the CPU and the GPU.

`RayTracing_DynamicTlas` (CPU) and `RayTracing_GpuDynamicTlas` (lavapipe)
check that objects in the room give the same hits, and the same AO, as the
same objects baked into the static TLAS; `RayTracing_LevelRendererRtao`
drives a two-part bundled crate through the level renderer: it occludes
where it stands, follows as it drives (refitted, never rebuilt), leaves the
tree when hidden, and switching the option off gives the static image
back.

The denoiser fix it needed: the history is half floats, and near 1 an
exponential average's step rounded to nothing (within 0.008 of the input
at 32 frames, twice that where the store rounds toward zero), so a
darkening that went away stayed for good: the AO under a vehicle that had
driven off, or after switching the option off. `rtao_temporal.comp` now
rounds the average to a half itself and moves at least one half toward
the new value. It applies to the static scene as well (where nothing moved
off, it changes nothing that the tests see).

### Half resolution (`enhanced.rtaoResolutionScale 0.5`)

`RtHalfRes` in `RtGpu.h`, three small passes around the same trace and
denoiser:

1. `rtao_downsample.comp` copies the G-buffer's texel (2x, 2y) into half
   texel (x, y), picked and not averaged, so depth and normal stay a real
   surface's. `halfGrid` shifts the projection's scales and jitter so the
   half texel's centre is that pixel's (`RayTracing_HalfGridMapsToFullPixels`
   checks it, odd sizes too).
2. The trace and the denoiser run on the half grid as on any G-buffer; the
   history reprojects between half grids. The footprint (the ray origin's
   offset) doubles with the texel.
3. `rtao_upsample.comp` rebuilds each full pixel from its four nearest half
   texels: bilinear weight × exp(−plane distance / 2% of depth) ×
   (n·n')³². Where none of the four lies on the pixel's surface it takes
   the one nearest its plane; sky stays unoccluded.

The upsample's output is the full-size image the 4×4 blur reads, as at
full size. Turning the picked texel through each 2×2 block frame by frame
(so the history would gather all four) was tried and dropped: the
half-size history smears it and SSIM fell (0.960 → 0.942 on cityblock-0).

## What was measured, and where

No GPU was available. Everything below ran on a cloud machine's CPU; the
"GPU" figures come from Mesa's lavapipe, which runs Vulkan compute on the
CPU, so they show that the shaders work and agree with the CPU, not how fast
a real GPU is. No game files were available either, so nothing ran on a real
map: the scenes are synthetic (`RtTestScenes.h`).

### CPU, 1920×1080, 1 ray a pixel, 4 frames

`rtbench --width 1920 --height 1080 --frames 4`. Work is BVH nodes plus
triangles visited per AO ray; SSIM is against exact RTAO after the 4×4 blur
the game applies. AO-ray BMA maps almost no tiles on these views, so it
does nothing either way.

| View | GTAO ms | Exact RTAO ms | Exact BMA, camera rays | Approx. BMA, camera rays |
|---|---|---|---|---|
| cityblock-0 (137k tris) | 191 | 307 (45 work/ray) | 0.97×, same image | 4.9× less work, SSIM 0.84 |
| cityblock-1 | 185 | 157 (21 work/ray) | 0.94× | 3.0×, SSIM 0.97 |
| corridor-0 (2.5k tris) | 270 | 305 (32 work/ray) | 0.96× | 6.0×, SSIM 0.54 |

The BVH of the 137k-triangle city block (287k placed) builds in 117 ms and
takes 10.5 MB.

### lavapipe (the compute shaders), 480×270, 1 ray

`rtbench --gpu 1 --width 480 --height 270 --samples 5`; mean time per
submit, and SSIM against 64 rays a pixel after the 4×4 blur (the
denoiser's after the 33 frames its history takes to fill, camera still).

| View | GTAO | Exact RTAO, 1 ray | Exact BMA | Approx. BMA, camera rays | RTAO + denoiser | Exact BMA + denoiser |
|---|---|---|---|---|---|---|
| cityblock-0 | 1.5 ms, SSIM 0.87 | 17.0 ms, SSIM 0.86 | 16.2 ms | 8.3 ms, SSIM 0.89 | 35.5 ms, SSIM 0.988 | 33.6 ms |
| cityblock-1 | 1.6 ms, SSIM 0.91 | 8.4 ms, SSIM 0.96 | 9.3 ms | 8.1 ms, SSIM 0.96 | 25.5 ms, SSIM 0.980 | 28.9 ms |
| corridor | 2.1 ms, SSIM 0.85 | 13.8 ms, SSIM 0.63 | 14.0 ms | 8.3 ms, SSIM 0.74 | 32.6 ms, SSIM 0.989 | 38.2 ms |

Exact BMA (camera rays sample the tiles, as `enhanced.rtaoBma` runs it) gives the same image as exact RTAO, denoised or not. GTAO is the game's pass on
the same G-buffer; its SSIM is against ray-traced AO, so it measures how
far apart the two methods are, not GTAO's quality. lavapipe runs all of it on the CPU,
so none of these times say what a GPU costs: the ratios between passes
there are not a GPU's either. The denoiser is not cheap by construction:
the two à-trous passes alone read up to 25 neighbours a pixel each, about
100 million taps a frame at 1080p, each reading depth, normal and AO.
Half resolution (below) cuts all of it by four.

### lavapipe, full against half size, 480×270

`rtbench --gpu 1 --width 480 --height 270 --samples 3`. Rows ending /2 run
at 240×135 and include the downsample and the upsample in their time;
SSIM is the full-size image's after the upsample, against 64 rays, after
33 still frames for the denoised ones. GTAO at half size gets its 4×4 blur
at half size, before the upsample (at full size its noise pattern would
stretch to 8×8).

| View | GTAO | GTAO /2 | RTAO + denoiser | RTAO + denoiser /2 | Exact RTAO /2, no denoiser |
|---|---|---|---|---|---|
| cityblock-0 | 2.4 ms, SSIM 0.864 | 4.1 ms, 0.853 | 33.8 ms, 0.988 | 14.0 ms, 0.960 | 6.2 ms, 0.766 |
| cityblock-1 | 1.8 ms, 0.908 | 2.9 ms, 0.883 | 25.0 ms, 0.980 | 8.4 ms, 0.948 | 4.5 ms, 0.914 |
| corridor | 2.5 ms, 0.851 | 4.5 ms, 0.832 | 40.8 ms, 0.989 | 16.4 ms, 0.954 | 7.7 ms, 0.479 |

At 960×540 (half grid 480×270) RTAO + denoiser /2 reaches SSIM 0.976,
0.953 and 0.978: the loss is edges thinner than two pixels, which shrinks
as the image grows, so 1080p on a real GPU is the figure that counts.
On lavapipe half-size GTAO is slower than full-size: its extra passes cost
more there than the samples they save, which says nothing about a GPU.
Half-size RTAO with exact BMA gives the same image as without.

### lavapipe, a moving camera, 480×270

`rtbench --gpu 1 --width 480 --height 270 --motion 1`: 48 frames per
scenario, the G-buffer rendered for each, SSIM against 64 rays of the
same frame's view, sampled every 6th frame from frame 6 (the first frames,
before any history, are left out) and on the first frame after a cut.
Mean SSIM (lowest):

| Scene, motion | GTAO | GTAO /2 | RTAO + denoiser | RTAO + denoiser /2 |
|---|---|---|---|---|
| cityblock, still | 0.868 (0.865) | 0.853 (0.849) | 0.988 (0.986) | 0.960 (0.959) |
| cityblock, pan 3 cm a frame | 0.871 (0.866) | 0.858 (0.853) | 0.977 (0.972) | 0.952 (0.945) |
| cityblock, pan 15 cm a frame | 0.872 (0.867) | 0.853 (0.848) | 0.974 (0.971) | 0.946 (0.939) |
| cityblock, turn 3° a frame | 0.896 (0.863) | 0.861 (0.831) | 0.963 (0.949) | 0.927 (0.905) |
| cityblock, cut at frame 24 | 0.893 (0.867) | 0.871 (0.849) | 0.977 (0.958) | 0.948 (0.925) |
| corridor, still | 0.850 (0.850) | 0.832 (0.832) | 0.988 (0.985) | 0.953 (0.951) |
| corridor, walk 3 cm a frame | 0.837 (0.828) | 0.818 (0.808) | 0.965 (0.956) | 0.923 (0.907) |
| corridor, walk 15 cm a frame | 0.826 (0.807) | 0.809 (0.794) | 0.945 (0.931) | 0.900 (0.878) |
| corridor, turn 3° a frame | 0.905 (0.836) | 0.898 (0.822) | 0.979 (0.959) | 0.966 (0.931) |

The camera pans sideways in the city block and walks along the corridor
(`TestScene::walk`); a pan whose camera passes through geometry, or ends
within 0.2 m of it, prints INVALID. Before that check the corridor's pans
went sideways, through a crate and the wall and out of the corridor, so
earlier corridor pan figures (GTAO 0.70 and 0.82 at 1440p and the like)
measured a camera inside geometry and mean nothing.

GTAO's SSIM is against ray-traced AO, so it measures how far apart the
methods are, not its own noise. The lowest denoised figures come after a
cut and when walking down the corridor at 15 cm a frame: walking forward
the view grows from its centre, so every frame the reprojection drops part
of the history, and the denoiser (camera-only reprojection, 32-frame
history) lags most there. A moving object and an
occluder that disappears can't be measured yet: the BVH holds static
geometry only, a rebuild resets the history, and the denoiser doesn't
read the motion vectors (see Limits).

The adaptive history against the old, same run (`denoise` against
`adapt`): mean SSIM (lowest), and the flicker, a surface's mean AO change
from one frame to the next in 1/255 (reprojected into the previous frame,
kept where all four taps' depth agrees, from frame 7, not across the cut):

| Scene, motion | old | adaptive | old /2 | adaptive /2 | flicker /2, old → adaptive |
|---|---|---|---|---|---|
| cityblock, still | 0.988 (0.986) | 0.988 (0.986) | 0.960 (0.959) | 0.960 (0.959) | 0.13 → 0.13 |
| cityblock, pan 15 cm | 0.974 (0.971) | 0.975 (0.972) | 0.946 (0.939) | 0.947 (0.939) | 0.64 → 0.65 |
| cityblock, turn 3° | 0.963 (0.949) | 0.963 (0.950) | 0.927 (0.905) | 0.928 (0.906) | 0.70 → 0.71 |
| cityblock, cut | 0.977 (0.958) | 0.980 (0.963) | 0.948 (0.925) | 0.949 (0.926) | 0.20 → 0.22 |
| corridor, still | 0.988 (0.985) | 0.988 (0.985) | 0.953 (0.951) | 0.953 (0.951) | 0.25 → 0.25 |
| corridor, walk 3 cm | 0.965 (0.956) | 0.966 (0.959) | 0.923 (0.907) | 0.925 (0.910) | 0.69 → 0.69 |
| corridor, walk 15 cm | 0.945 (0.931) | 0.949 (0.940) | 0.900 (0.878) | 0.905 (0.889) | 0.86 → 0.87 |
| corridor, turn 3° | 0.979 (0.959) | 0.979 (0.959) | 0.966 (0.931) | 0.967 (0.931) | 0.78 → 0.78 |

Still frames are the same image; moving, it gains a little and flickers as
much. Things that gained more were tried and dropped, each for its
flicker: a shorter history (8 frames: walk 15 cm /2 0.926), Catmull-Rom
resampling of the history (+0.006), shortening it as the view magnifies,
comparing normals (3 to 4× the flicker), and a 5×5 spatial fill for
disoccluded pixels (lower SSIM after the cut and in the first still frames,
blurred twice with the à-trous). What's left of the corridor's loss is the
history's resampling and lag, which cost noise to remove. The case an
adaptive history is mostly for, an occluder going away from a surface that
stays put, isn't measured: it needs moving geometry first (see Limits).
On lavapipe the two take the same time within its noise; the adaptive one
reconstructs four positions a pixel more and fetches nothing more.

Rows `mv` and `mv/2` are `adapt` and `adapt/2` with the history by the
motion vectors, made from the G-buffer the way the game draws them. The
benchmark's scenes move only the camera, so the vectors are the camera's
and the figures come out the same as `adapt`'s to the fourth decimal (the
corridor still /2: 0.9530 against 0.9527): it checks the reprojection by
the vectors against the camera's, jitter and half grid included, and its
cost, which is within lavapipe's noise. A moving mesh's gain is in the
test above.

The test's figure below (0.88 while panning 3 cm a frame) is at 200×112
against 256 rays after one history's length; this table is at 480×270
against 64 rays, so the two don't compare directly.

Stability, in the tests (`RayTracing_GpuDenoiserConverges`,
`RayTracing_LevelRendererRtao`): against 256 rays a pixel, SSIM goes from
0.59 for one raw ray to 0.88 after the first denoised frame, 0.95 after 33
frames, and 0.88 while the camera pans 3 cm a frame. The mean change from
one frame to the next falls from 0.070 to 0.0004. In the renderer, no pixel
changes by more than 2/255 between two still frames once the history has
filled (6244 pixels did without the denoiser).

### What it shows

- Exact BMA doesn't pay for AO. AO rays are short (1.5 m) and start on a
  surface, so the tree's root is close to where they end anyway; the
  map's sampling pass costs more than the skipped nodes save.
- Approximate BMA cuts the work by up to 6×, by dropping occluders outside
  the tile's subtree. That is visible: contact shadows go missing at
  corners and under overhangs (`*-diff-bma-approx-x4.png`). On views where
  it is nearly harmless (cityblock-1) it also saves nearly nothing.
- Its misses are structural, not noise: occluders outside the tile's
  subtree are never tested. Accumulation and filtering smooth noise but
  can't bring back an intersection that was never found, which is why it
  stays out of the game.
- RTAO itself differs from GTAO where it should: occluders off screen and
  behind the camera count, and there is no screen-space halo. One raw ray
  a pixel is noisy and TAA doesn't clean it up (its colour clamp keeps the
  noise); with the denoiser one ray converges to the many-ray image.

The paper measured BMA with Embree on the CPU, mostly for primary and
shadow rays; its gains don't carry over to short AO rays.

### Soldiers (`enhanced.rtaoSkinned 1`)

The second stage: deformable BLASes, kept apart from the rigid objects'
TLAS update. A soldier's mesh moves every frame, but its triangles and
their grouping don't, so the tree is built once per model and only its
boxes change.

| Per | Built | Each frame |
|---|---|---|
| Skinned model and LOD | `rt::DeformTopology` (`RtScene.h`): a SAH tree over the bind pose, its triangles in leaf order, its interior nodes by level (deepest first), a box per bone over the bind positions that use it; uploaded to the GPU once | Nothing |
| Soldier | Nothing | Its room in the scene (`Scene::allocateDeformable`), its palette (meshToBone × pose, three float4 columns a bone), its box in the TLAS from the bones alone (`rt::posedBounds`: each bone's box placed by its matrix) |
| GPU | `rt_skin.comp`, one workgroup a soldier | Skins each leaf's triangles (two bones, as `mesh.vert`), writes them and the leaf's box, then the interior boxes a level at a time, a barrier between levels |

- The CPU sends the palette and a 64-byte job a soldier, never the
  vertices: about 1 KB a soldier with the soldier's 20 bones (the game's
  have more), against about 290 KB for its BLAS skinned on the CPU.
- The TLAS takes each soldier's box from the CPU (the union of its bones'
  boxes, a little larger than the mesh), so nothing is read back.
- A refit keeps the tree's quality over a stride: its SAH cost is 1.06×
  a tree rebuilt for the pose on average, 1.08× at worst (header of
  `rtbench --skinned`). No rebuild path is needed for a walk.
- `rt::deformBlas` does the same on the CPU: the tests' reference, and
  `rtbench`'s for the AO.
- `LevelRenderer::placeRtSkinned` takes the skinned meshes drawn this
  frame with a pose (from the animation prepass), nearest the camera
  first, until the room is full (131,072 triangles, about 14 MB on the
  GPU and as much on the CPU, reserved only with the option on); a model's
  file is read and its tree built the first time it's drawn. The palette
  is the one the game draws with (`skinPalette`), each material's rig
  after the previous ones'.

`RayTracing_DeformBlasMatchesRebuilt` (CPU) checks the refitted tree gives
the same hits as one rebuilt for the pose, and that the bones' box holds
the mesh; `RayTracing_GpuSkinnedMatchesCpu` (lavapipe) that six soldiers
skinned on the GPU give the same AO as on the CPU, with and without BMA,
uploading only the palette and the jobs; `RayTracing_SkinnedMeshInputReadsBonesByRig`
that the game's file gives each vertex its rig's bones. Not tested: a real
soldier in the level renderer (the test level has no skeleton, so no pose).

#### Leaving out the soldiers that can't matter (`enhanced.rtaoCull 1`)

A soldier changes the AO only where an AO ray hits it, and an AO ray
starts on a surface in view (at most 0.15 m off it) and is 1.5 m long. So
a soldier none of whose box, grown by 1.66 m, holds a surface in view
can't change a pixel's AO. `rt_skin.comp` checks that first, against this
frame's G-buffer, before it skins anything:

- `rt::surfaceReach` (CPU, each soldier): the grown box's corners
  projected to the screen, 2 texels more each way (the jitter, the half
  grid), and their nearest and farthest depth. Off the screen: nothing
  to test, it is left out; a corner behind the near plane, or over 16,384
  texels to test: kept untested.
- The shader reads those texels (every second one each way at half size,
  as the trace) for a depth between the two. With none, it skins nothing
  and puts the BLAS's root box far off, so every ray leaves it at the
  root. The TLAS still takes the box from the bones, as before.
- What it leaves out: soldiers behind walls or other soldiers and,
  when the box is off the screen, those out of view. The draw list is
  already culled to the view, so most of the gain is the hidden ones.
- Not changed by it: a soldier just out of view whose AO would still
  reach a surface in it doesn't occlude, with or without it, because
  soldiers come from the draw list.

`RayTracing_GpuSkinnedCullMatchesCpu` (lavapipe) checks it: three soldiers
in view, two behind a wall and one out of view; the three left out and the
AO the same as on the CPU with all six, and a soldier in view forced out
changes it (the cull does take effect).

#### Coarser LODs for the trace (`enhanced.rtaoSkinnedLod`)

A soldier traced on a coarser LOD than the one drawn costs less to skin,
refit and traverse, but its surface stands off the drawn one, so an AO
ray from a pixel on the drawn soldier may start inside the coarse hull
and hit it: false self-shade. The control is a nearest hit per instance:

- When a model's coarser LOD is first used, its *slack* is worked out
  once on the CPU (`rt::lodSlack`): the farthest any of its triangles'
  corners, edge midpoints and centres lies from the drawn LOD's surface,
  in the bind pose, by a nearest-triangle search over a BLAS of the drawn
  LOD.
- The instance carries it (`tMin` in the TLAS entry, which was padding),
  and the BLAS traversal ignores hits nearer than it, on the CPU and in
  `rt_trace.glsl`. A ray's t is the same in the mesh's space, so no
  scaling is needed.
- The palette comes from the traced LOD's own rigs: each LOD of a
  skinned model has its own.
- Changing the setting drops the soldiers' trees and builds them again.

On the test soldier (LOD 0: 3,652 triangles, LOD 1: 968, LOD 2: 308),
three soldiers, 192×128, 16 rays, against LOD 0 traced
(`RayTracing_SkinnedLodSelfOcclusion`; 2,313 pixels on the soldiers):

| Traced | Slack | Soldiers: mean change, px darker by 0.1 | Elsewhere: mean change, px lighter by 0.1 |
|---|---|---|---|
| LOD 1, no cut | | −0.0014, 4 | −0.0002, 0 |
| LOD 1, cut | 0.010 m | −0.0002, 3 | −0.0002, 0 |
| LOD 2, no cut | | −0.0152, 63 | −0.0009, 0 |
| LOD 2, cut | 0.048 m | −0.0017, 14 | −0.0008, 12 |

- LOD 1 barely self-shades; LOD 2 does, and the cut takes away about
  four fifths of it.
- What the cut costs: real hits within the slack. With LOD 2, 12 pixels of
  contact shade by the feet get lighter.
- `RayTracing_GpuSkinnedLodMatchesCpu` (lavapipe): LOD 2 with its slack
  gives the same AO on the GPU as on the CPU, and without the cut more
  pixels darken.
- Not measured: the game's own soldier LODs, which need the game's files.
  The slack is from the bind pose; a bent elbow can stand further off.

On lavapipe, 640×360, the GPU update for 128 soldiers (skinning and
refit) is 15.8 ms on LOD 0, 4.8 ms on LOD 1 and 2.0 ms on LOD 2
(`rtbench --skinned 1 --gpu 1 --lod N`); `rtbench`'s G-buffer there is the
traced LOD's own, so it measures the time, not the self-shade.

### CPU, soldiers (`rtbench --skinned 1`), 960×540, 1 ray

The city block with N soldiers (3,652 triangles and 20 bones each)
walking round the square for 60 frames, each its own phase of the stride.
On the cloud machine's CPU, 2 frames a figure for the AO, so its times are
rough; nodes per ray and the bytes are exact. "Place" is the CPU's whole
part with the GPU skinning: the rooms, the boxes from the bones and the
TLAS refit; "CPU skin" what skinning them there as well would add.

| Soldiers | Place ms (worst) | CPU skin ms | Upload B/frame: GPU path / CPU path | AO ms: with / none | Nodes/ray: with / none |
|---|---|---|---|---|---|
| 16 | 0.031 (0.089) | 1.3 | 18 400 / 4 642 272 | 82 / 74 | 43.8 / 42.9 |
| 32 | 0.058 (0.077) | 2.6 | 36 832 / 9 284 576 | 72 / 74 | 46.1 / 42.9 |
| 64 | 0.113 (0.161) | 5.2 | 73 632 / 18 569 120 | 104 / 74 | 49.9 / 42.9 |
| 128 | 0.254 (0.445) | 11.1 | 147 296 / 37 138 272 | 99 / 74 | 55.0 / 42.9 |

- The CPU's part grows linearly, about 2 µs a soldier: 0.11 ms at 64.
- The upload is about 1.1 KB a soldier a frame (its 20 bones' palette, its
  job, its TLAS entry), 256 times less than its BLAS would be.
- Nodes per ray grow 2 to 28% from 16 to 128 soldiers.
- The GPU's time for the skinning and refit, and RTAO's with them, need
  real hardware: `rtbench --skinned 1 --gpu 1` (and `measure.sh`) gives
  both, and how many pixels' AO differ from the CPU's. On lavapipe they
  differ in none, at every N.
- The last columns, with the GPU: how many soldiers `enhanced.rtaoCull`
  leaves out in the last frame's view, the update with it, and the pixels
  whose AO then differs from the CPU's with all of them. In the city
  block the buildings hide 2 of 16 to 11 of 128 (640×360 on lavapipe:
  the update 14.6 ms to 13.0 ms at 128), and no pixel differs.
- The profile, with the GPU: the update's parts on the last frame, each
  alone in a submit, its median less an empty submit's (SDL GPU has no
  timestamp queries): `upload` the copies (the palettes, the jobs, the
  TLAS room), `skin` the leaves (corners skinned, triangles and leaf boxes
  written), `refit` the interior boxes a level at a time over the skinned
  leaves, `sk+rf` the two in one dispatch as the game runs them, and
  `trace+` RTAO with the soldiers less without (`gpu room` less `gpu
  none`). `RtGpu::deform` takes the stages for it (rt_skin.comp's
  `counts.z`); the game always runs all three.
  `RayTracing_GpuSkinnedStagesMatchWhole` (lavapipe) checks that the
  stages apart leave the same AO as the whole, and that the skinning
  without the refit doesn't.
  On lavapipe (640×360, 10 samples) the skinning is nearly all of it:
  at 128 soldiers on LOD 0 upload 0.02, skin 18.0, refit 2.2 ms (LOD 2:
  1.5 and 0.7 ms). Its trace times are too noisy there for `trace+`;
  the ratios on a real GPU need its own run.
  On an M4 Pro (8dad16b, 1280×720, 128 soldiers, LOD 0 / 1 / 2) the
  upload came first, 1.30 / 0.41 / 0.20 ms, growing with the soldier's
  triangles though the bytes copied were the same 147 KB: in step with
  the size of the copy's transfer buffer, then made for the deformable
  room written by the CPU as well (37 MB at LOD 0), which the GPU path
  never copies. It is now the TLAS room's alone, grown only when the CPU
  writes the deformable room. Skin 0.44 / 0.19 / 0.12, refit 0.20 /
  0.14 / 0.10, the trace about 0.3 ms at every LOD. After the fix
  (b57fc6d, same run) the upload is 0.11 to 0.13 ms at every LOD and the
  whole update 0.80 / 0.21 / 0.17 ms (1.86 at LOD 0 before); LOD 0's
  rest is the skinning (0.42) and the refit (0.19).

### CPU, moving objects (`rtbench --dynamic 1`), 960×540, 1 ray

The city block with N tanks (hull and turret: 2N instances) driving round
the square for 60 frames at 8 m/s, turrets turning; the AO rays in the
last frame's view three ways: in the room, baked into the static TLAS, and
none. On the cloud machine's CPU, 2 frames a figure, so the times are
rough; nodes per ray and the bytes are exact.

| Tanks | Build ms | Refit ms (worst) | Rebuilt | Upload B/frame | AO ms: room / baked / none | Nodes/ray: room / baked / none | Pixels differ |
|---|---|---|---|---|---|---|---|
| 10 | 0.028 | 0.002 (0.004) | 0 | 2 528 | 107 / 89 / 87 | 50.3 / 46.7 / 42.9 | 0 |
| 25 | 0.048 | 0.004 (0.010) | 0 | 5 792 | 101 / 89 / 87 | 55.3 / 46.5 / 42.9 | 0 |
| 50 | 0.098 | 0.008 (0.028) | 0 | 10 592 | 103 / 91 / 87 | 53.7 / 45.4 / 42.9 | 0 |
| 100 | 0.191 | 0.015 (0.042) | 0 | 20 448 | 170 / 147 / 87 | 75.7 / 66.4 / 42.9 | 0 |
| 200 | 0.571 | 0.045 (0.069) | 0 | 41 312 | 135 / 121 / 87 | 75.4 / 62.7 / 42.9 | 0 |

- The refit holds the tree's quality while they drive: no rebuild in 60
  frames at any N. Its CPU cost is tens of microseconds at 200 tanks.
- The upload is about 100 B an instance a frame, the static data none.
- Two TLASes cost 8 to 20% more nodes per ray than the same tanks baked
  into one, and the AO is the same to the pixel.
- Not measured here: the GPU side on real hardware (lavapipe's times mean
  nothing), and a real map's vehicle counts. `rtbench --dynamic 1 --gpu 1`
  (and `measure.sh`) adds the GPU's: each frame's upload and RTAO with
  the tanks and without.

## Running it on your machine

Build (Release):

```sh
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
nice ninja -C build/release -j 6
```

The tests (CPU reference, GPU against CPU, the denoiser, the renderer's
end-to-end frames). `BF2142_RT_PNG_DIR` saves the frames: no AO, GTAO, RTAO
on its first frame and after the history fills, RTAO with 4 rays and with
exact BMA, each with and without TAA.

```sh
BF2142_RT_PNG_DIR=/tmp/rt nice build/release/tests/bf2142_tests RayTracing_
```

Everything below in one go, on this machine's GPU: `measure.sh` builds
what it needs, runs the GPU benchmark at 1920×1080 with 1 and 4 rays (the
game's GTAO pass first, then each RTAO mode, each with its time over
GTAO's, at full and half size), the moving-camera scenarios with 1 ray
and the moving objects' benchmarks on the GPU (`--dynamic 1` and
`--skinned 1`: tanks and soldiers; the soldiers again on LOD 1 and 2 at
half size), and, given the game and a recorded
demo, plays the demo with GTAO, RTAO, RTAO with exact BMA, RTAO with 4
rays, RTAO at half size and that with the vehicles and soldiers traced (also
with the soldiers culled and traced one LOD coarser). It writes
`rt-measure-<host>/` with a `summary.txt` to send back. The benchmark alone
takes a few minutes; the game adds 90 s a mode (`--seconds`).

```sh
git fetch origin && git switch feature/enhanced-raytracing && git pull --ff-only
bash src/Render/Enhanced/RayTracing/measure.sh --size 1920x1080 --samples 100
bash src/Render/Enhanced/RayTracing/measure.sh --game "$PWD/source/Battlefield 2142" --demo cerbere
```

On Windows, run it from Git Bash or MSYS2 with the native CMake, Ninja and
compiler, not from WSL.

What to trust in it:

- Each mode is checked for what it ran. BMA and the denoiser fall back to
  plain RTAO in the game when their pipelines or buffers can't be made;
  the benchmark prints such a mode as INVALID and the run fails, instead
  of timing plain RTAO under their name.
- A submit that failed (no fence) has no time. Its mode is INVALID too,
  and none of its times count.
- `bmaC+dn` is what `enhanced.rtaoBma 1` runs in the game: exact BMA with
  camera rays, then the denoiser.
- Rows ending `/2` are `enhanced.rtaoResolutionScale 0.5`: their time
  includes the downsample and the upsample to the full size, and their
  SSIM is the full-size image's. `vs gtao` stays against full-size GTAO;
  `gtao/2` is GTAO at the same half size.
- The motion figures (`--motion 1`) compare each sampled frame against a
  reference of that frame's own view, not the still one.
- Both GTAO and RTAO read the same RGBA32F G-buffer (the game's is
  RGBA16F), and the 4×4 blur after either is left out: it is the same pass.
  `vs gtao` is RTAO's cost over GTAO's, not over nothing.
- Times are fence times of whole submits, an upper bound.
- The game presents with vsync, so its frame time only shows a mode that
  takes longer than the refresh interval; the benchmark's times show the
  difference below it. `BF2142_NO_VSYNC=1` (`measure.sh --no-vsync`)
  presents without it, immediate where the driver has it, else mailbox;
  the log's `gpu:` line says which.

The GPU benchmark by hand (Metal on a Mac, Vulkan on Windows and Linux):

```sh
build/release/src/Render/rtbench --gpu 1 --width 1920 --height 1080 --samples 40 --out rt-gpu
build/release/src/Render/rtbench --gpu 1 --width 1920 --height 1080 --rays 4 --samples 40 --out rt-gpu-4
build/release/src/Render/rtbench --gpu 1 --width 1920 --height 1080 --samples 3 --motion 1 --out rt-gpu-motion
```

SDL GPU has no timestamp queries, so each dispatch is timed by its fence:
the whole submit's wall time, an upper bound. The CPU benchmark:
`rtbench --width 1920 --height 1080 --frames 4 --out rt-cpu`.

In the game, the frame time with GTAO, exact RTAO and RTAO with BMA, mean
and p95 from `BF2142_FRAME_STATS`. Play the same demo with each so the views
match (see the README's demo section). `measure.sh --game-only --game <dir>
--mod <modPath> --demo <name> --no-vsync` runs them all; a demo recorded
under a mod needs `--mod`, or its level isn't found and it plays on in an
empty world (the script stops then).

On an M4 Pro, Suez_Canal (Project Remaster), vsync off: the scene 1,126
static instances and the 1025×1025 terrain, 168,286 triangles, 16.7 MB,
built once in about 200 ms. Frame mean GTAO 11.86 ms, RTAO 11.71, the half
modes 11.1 to 11.5, 4 rays 16.40. The frame waits on the GPU (acquire about
9.5 of 11.6 ms), so one ray costs what GTAO does; the half modes' lead is
within the drift over the session (about 0.7 ms in run order). By hand:

```sh
B=build/release/src/Main/bf2142; G="$PWD/source/Battlefield 2142"
P="+enhanced.rtao 1 +enhanced.rtaoResolutionScale 1 +enhanced.rtaoHistory 0 +enhanced.rtaoMotion 0 +enhanced.rtaoGhost 0"
P="$P +enhanced.rtaoDynamic 0 +enhanced.rtaoSkinned 0 +enhanced.rtaoSkinnedLod 0 +enhanced.rtaoCull 0" # plain RTAO
for opts in "+enhanced.rtao 0" "$P" "$P +enhanced.rtaoBma 1" "$P +enhanced.rtaoRays 4" \
            "$P +enhanced.rtaoResolutionScale 0.5" "+enhanced.rtao 1"; do
  BF2142_FRAME_STATS=10 $B --game "$G" --demo cerbere --demo-camera Demos/cerbere-def.bf2142cam \
    +enhanced.enabled 1 +enhanced.ssao 1 $opts
done
```

Screenshots of one view, before and after:

```sh
for rtao in 0 1; do
  $B --game "$G" +level Cerbere_Landing +enhanced.enabled 1 +enhanced.taa 0 +enhanced.rtao $rtao \
    --camera x/y/z/yaw/pitch --screenshot cerbere-rtao$rtao.png
done
```

## Limits

- Moving objects occlude through `enhanced.rtaoDynamic` (rigid ones) and
  `enhanced.rtaoSkinned` (soldiers), both on with `enhanced.rtao`; at 0
  the trace holds static geometry only. Debris doesn't occlude yet. A vehicle seen
  for the first time joins half a second after its meshes are read (a
  scene rebuild that packs and uploads every BLAS again: a BLAS pool on
  the GPU would upload only the new one). Its file is read and its BLASes
  built on the main thread, a hitch the first time each kind comes into
  view; the same for a soldier's model and its tree.
- Soldiers: two bones a vertex, as the game draws them; past the room
  (131,072 triangles, nearest first) the rest don't occlude. The room's
  CPU copy (about 14 MB) is never written while the GPU skins: kept only
  because the scene's layout has it.
- Where an occluder drives off, the floor it uncovers keeps its AO about
  as long as the history (a ghost, by the camera or by the vectors) unless
  `enhanced.rtaoGhost 1`: then within about 5 frames to 90% and 10 to 95%
  (lavapipe, above), slower where the change is faint.
- One BVH for the whole level, built on the main thread (`FrameStats`
  logs it as a load stage). Its size and time on a real map are unknown.
- Alpha-tested materials (foliage, fences) don't occlude.
- With `enhanced.rtaoMotion 0` the denoiser reprojects by the camera
  only, so moving vehicles and soldiers can ghost or carry shading;
  `enhanced.rtaoMotion 1`, the default with `enhanced.rtao`, reprojects
  them by the motion vectors. Those are 2D: the depth test still uses the camera's
  reprojection, so a mesh moving fast along the view starts over, and an
  exact test would need last frame's depth (a third channel in the motion
  target), left for the dynamic BVH. History is kept by depth
  alone (within 5% of it: 5 m at 100 m against a 1.5 m radius), with no
  normal test and no explicit reset on a camera cut (the adaptive history,
  `enhanced.rtaoHistory 1`, adds both). Once full, a new frame weighs 1/32:
  about 0.4 s to move halfway to a change at 60 fps, 1.2 s to 90%; an
  occluder that goes away while the surface stays put fades out over that
  time unless `enhanced.rtaoGhost 1` (above).
- An occluder that goes away is measured on lavapipe in small scenes
  (`RayTracing_GpuGhosting`, `RayTracing_LevelRendererRtao`); the motion
  benchmark's scenes move only the camera, and `rtbench --dynamic` and
  `--skinned` measure cost, not the image. Its GPU times are a submit's
  wall time, the fence's wait included (printed first: SDL GPU has no
  timestamp queries), not the shader's alone.
- At half size, detail thinner than two pixels (a pole, a thin ledge's
  contact shadow) is lost or widened; the upsample keeps depth and normal
  edges sharp but can't recover what the half grid didn't sample.
- A TLAS rebuild reuses the BLASes built on the CPU but packs and uploads
  all of them again; persistent BLAS buffers on the GPU would upload only
  the TLAS.
- No hardware ray tracing, reflections or GI: out of scope.
