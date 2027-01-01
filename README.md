# Patina

Textures generated from geometry, baked per part the way a texturing tool bakes them.

1. A part's faces are unwrapped into one atlas (`atlas.hpp`).
2. Each texel is traced back to where it lies on the solid.
3. From there the bake works out what the surface is like:
   - how convex it is (edges);
   - how concave it is (creases);
   - how enclosed it is by the part's own surfaces (recesses, inner corners);
   - how near it is to where hands rest (contact spheres placed by the author).
4. A smart material (`material.hpp`) turns those maps, broken up by 3D noise, into layers: an sRGB albedo and a metal-rough texture (`bake.hpp`).

Exposure rays hit the triangles the caller gives (`occluders.hpp`, a bounding volume hierarchy): in the C API, the part itself, within the material's reach (`Material::reach`). The scene's weather (`Weathering` in `bake.hpp`) gives the directions up, toward the rain and toward the sun.

There are no dependencies. The caller brings the meshes and encodes the images. An engine's adapter does that for a whole scene, and lives with the engine: nothing here knows of one. A part's wear reads nothing of the other parts, so it is easy to predict and a part is baked again only when it, its material or a contact over it changes.

## C API and host plugins

`include/patina/patina.h` bakes one part from plain C (`patina_bake_part`): its mesh, pose, contacts, focus, weather and smart block in; the part laid out in its atlas and the RGBA images out. `patina_part_key` gives a key for everything that bake reads (the code, the material, the part, its pose and the contacts that reach it), so a host that keeps its bakes redoes only the stale ones. Hosts use it through thin adapters that live with the host, not here.

## On the GPU

Where there is a Vulkan device, `patina_bake_part` bakes on it (`src/gpu`); the CPU's bake (`bake.cpp`) stays the reference, and does the part whenever the device can't.

- **Only what is read.** A bake is a list of stages (`plan.hpp`), each measuring or drawing maps, and one whose maps neither the material nor another stage reads is left out, here and on the CPU and in WebGL2. Where texels are coarse (over 3 mm) every texel is judged by what is measured round it (`bands.glsl`), so all of that is read.
- **One chain a part.** The atlas is laid out on the CPU, the mesh uploaded once, and every step runs as a chain of dispatches (at full speed of 10 ms or more, at a pace as long as a submission; sized from what the last ones took, by the texels the charts have, not the empty ones between), in submissions of about a tenth of a second, fewer steps in each where a step hasn't been timed yet. What is learned of a stage (`src/gpu/pace.hpp`) is two times: how long a wave of dispatches with nothing to wait for between them takes however few texels it has, which is its slowest texel's, and how long each texel adds. So a stage of slow texels isn't cut finer for being slow; its waves are long beside what they take to start. Of the waves of about one length the middle one counts, so that other programs' turns on the card don't. Where texels are coarse, those near an edge are judged at up to 49 points and the others at one: the material's stage works out four of a texel's points in a dispatch, and goes on in the next. Only the finished 8-bit images are read back.
- **A device of its own**, for compute alone, on a low-priority queue where the driver offers one, so a game's frame goes first. The loader is opened when the first part is baked: nothing links to Vulkan. It needs Vulkan 1.2, 64-bit integers and buffer addresses. Exposure uses ray queries if there are any, else the CPU's hierarchy walked in the shader: the same rays, the same result.
- **Beside a host's frames** even a low-priority queue gives way only between submissions. Measured with a 144 Hz test frame on the same card (6.9 ms a frame), one part at a time, 6 s each, twice:

  | | Parts in 6 s | A frame of 2.1 ms: middle, 99th percentile, worst | A frame of 6.4 ms: middle, 99th percentile, worst |
  |---|---|---|---|
  | No bake | | 2.1, 2.6, 2.7 ms | 6.4, 7.1, 7.3 ms |
  | At full speed | 26 | 3.9, 5.8, 6.4 ms | 13.5, 17.5, 18.5 ms |
  | `patina_set_gpu_pace(1, 0.5)` | 14 | 2.5, 3.9, 4.7 ms | 9.2, 11.8, 12.2 ms |
  | On the CPU | 2 | 1.6, 3.2, 7.6 ms | 5.9, 8.1, 10.1 ms |

  (Parts: beside the short frame.) So a pace is for frames with a few milliseconds to spare: none of the short ones came late, but of the long ones, which had half a millisecond, three in four did, against 3 in 100 beside the CPU's bake. `patina_use_device(0)` keeps to the CPU, for a host whose frames fill the card.
- **At a pace.** `patina_set_gpu_pace(submissionMs, idleMs)` cuts a part into submissions of about that long and leaves the card alone after each, whichever part's it is; 0, 0 (as at the start) is full speed. It can change at any time, and the images stay the same. The steps can only be cut as well as their times are known, so the first parts of a new material go over it; a submission takes at least its slowest texel's time, and where that is most of the pace it is twice that, or next to nothing would be done in each; and the driver's building of what rays are traced in is one piece. `patina_longest_gpu_submission` tells the longest so far, by the card's clock, as soon as it is done: a host can look at it every frame and stop baking on the card.
- **Drops of a flow** run down the part a few steps at a time, all together. Where there are up to 4096, each has a group of 64 invocations, which look at the texels round it together (`TEAM` in `flow_steps.comp`): a drop's steps wait for each other, and a few hundred by one invocation each leave a card idle. More have one each.
- **Materials** become SPIR-V directly (`spirv_graph.cpp`), written into templates compiled at build time by `glslc`; no compiler is needed at run time. Each material's pipeline is made once, and only the parts that need it wait for it.
- **The same bytes.** The CPU and the device give the same images, bit for bit: both work in float, from one text (`src/gpu/shaders/*.glsl`, which C++ compiles too, through `shared_shaders.hpp`). It uses none of GLSL's own `sin`, `pow` or `dot`, which every device rounds its own way; quotients and roots are brought to IEEE's last bit, no multiplication is fused with a sum, and a colour's factors are grouped when an expression is read, as a driver would group them itself. What is added up from any thread is added in whole numbers. Only a ray that grazes a triangle's side can come out otherwise where the card has rays of its own. A part's key doesn't say which baked it.
- **Float, everywhere.** No step of the bake uses a double. What stays in double is what comes in that way: a material's numbers as its file has them, the C API's inputs, and with them where a contact lies on its part, which is worked out before anything is rounded.
- **Failures.** No device, a device lost, a submission over 20 s or not enough memory: the CPU does the part, from its start, and stderr says why: once where there is no device, else for each part by name. No picture is read back from a bake that failed. The 20 s are for each submission, from when those of other bakes ahead of it are done. A bake that goes over them submits nothing more, and what it used stays as it is until the card is done with it; the bakes beside and after it go on, on the same device. After six failures of the device with no bake done between them it isn't tried again, and the CPU does the rest.
- **Told.** `patina_baked_backend` says what baked a part (`vulkan`, `webgl2`, `cpu`) and `patina_baked_fallback_reason` why it wasn't the card. A part that fails the card by itself goes to the CPU, and has another try after 16 more bakes on the card, then after 32: other programs may have kept it busy past the time a bake is given. The third time is the last.
- **Memory** is kept for the next bake, 1.5 GB at most, or what `patina_set_gpu_memory` says (at full speed a single big part may take more; at a pace one over the host's limit is the CPU's); `patina_release_memory` gives it back. It is in blocks of 32 MB, or of one piece that is larger: a part that needs more has blocks added, and none is freed for that until the limit, as freeing takes some drivers 0.25 ms a MB and may hold up the host's own calls. At a pace, blocks are freed one at a time with the idle time between them. `patina_bakes_at_once` says how many parts are worth baking at a time.
- **At the end** a host calls `patina_shutdown`, after its last bake and before `main` returns. The driver may still be compiling better versions of the pipelines on a thread of its own, and `exit` would take the compiler's state away under it.

`PATINA_DEVICE=cpu` bakes on the CPU alone, `gpu` on the device alone (a failure is then the part's error), `gpu-bvh` likewise without ray queries. `PATINA_STAGE_TIMES=1` prints each step's time. `-DPATINA_VULKAN=OFF` builds without it, as does a build for Android, or one that finds no `glslc` or Vulkan headers.

**The next step: encoding there too.** Compressing the textures (UASTC, in an engine that keeps them so) now takes more processor time than the bake. Written as another chain of dispatches after the last step, only the compressed blocks would be read back, a quarter of the bytes. Our bakes use few of UASTC's modes: 8 (one colour) for 52 % of the albedo's blocks and 80 % of the normals', and 0, 1, 4, 5, 6 and 8 for about 98 % of the other maps' blocks; the albedo's alpha needs 10 to 13 as well. That is about ten of the 19 modes, with a search over their end points and partitions. The rest is the .basis file's header and the mip levels, made before encoding. This is an estimate from which modes the processor's encoder picks: how close ten modes come to its quality has to be measured first.

## In WebGL2

`patina_use_webgl2(getProc, ...)` gives Patina a WebGL2 (or OpenGL ES 3.0) context of the host's, with `EXT_color_buffer_float`, for that thread's bakes. Where there is a Vulkan device, that is used instead.

- **Stage by stage, read back once.** The bake is a list of stages (`plan.hpp`), each drawing maps that later ones read. In WebGL2 (`src/gl`) a stage is a pass or a few over the atlas and its map a layer of one texture, so nothing leaves the card until the finished images are read, all in one, at the end. Heavy passes go a band of rows at a time, so that a browser doesn't give the context up.
- **What the CPU still does first.** The atlas, sorting points into cells, and the `flow` and `flecks` generators (and any map those read), which write to texels anywhere: WebGL2 has no such writes. Their maps are uploaded; none come back. Where each texel is on the solid is drawn, triangle by triangle, the nearest by its depth; the CPU works it out too only where it has a stage to draw, or a `blur` or `branches` to sort texels for. If anything fails, the CPU does the whole part, and stderr says why once.
- **The same shaders.** Each stage's arithmetic is one text in `src/gpu/shaders` for both APIs, and for C++: the scratches, flecks, water, exposure, blur, normals and the rays are drawn by the same text on the processor. Only the curvature is written twice, there for four points at a time (`simd4.hpp`): point by point it took two thirds of a bake. For WebGL2 CMake turns it into GLSL ES 3.00: 64-bit words into pairs of 32. What differs is how data is reached: `src/gl` has its own `numbers.glsl` (64-bit arithmetic), `read.glsl` (textures for buffers) and a short main for each stage. `spirv_graph.cpp` writes a material's expressions for both, as SPIR-V or as text.
- **One operation a shader.** Each does one thing, told by a struct of its own with every address and number named (`src/gpu/shaders/part.h` for Vulkan, uniforms of the same meaning in WebGL2). What is between them has as many channels as it has numbers, and as many bits as what is done with them asks: 32 where they are added or compared as the CPU's are, halves for the colours that are only averaged, 8 bits for flags in WebGL2 and for what is read back.
- **Quick to compile.** A browser takes the context away from a page whose shader takes its driver too long, so a material's text is kept short: its noises of the same point are worked out in one loop, and what only coarse texels need (over 3 mm: an edge's wear in bands) is left out where they are finer. At coarser texels the slowest, `granite`, takes a driver twice as long, which a browser may not wait for: the part is then the CPU's.
- **Nearly the same bytes.** WebGL2 lets a driver fuse a multiplication with a sum, round a quotient its own way and rearrange sums, and can't be told not to. In the test parts at most 1 texel in 400 differs from the CPU's, nearly all by 1 of 255 (a few, on the other side of a grain's or a layer's border, by more); for most materials it is 1 in several thousand. The debug values, which can be lines far finer than a texel, differ in up to 1 in 40. It grows with the distance from the scene's origin, for a part baked in place (`PATINA_POSED`): at 50 m up to 1 texel in 100, nearly all by 1; at 500 m up to 1 in 30, a few of them by 10 to 35 (the other side of a chip's border). Parts baked in their own frame (`PATINA_INTRINSIC`, `PATINA_SPLIT`) don't have that.
- **The first bake of a material** waits for the driver to compile its shaders; the parameters aren't part of them.
- **Kept for the next bake.** Programs and where their uniforms are, and up to 256 MB of the images drawn to, with their framebuffers: many drivers take longer to make these than to draw. `patina_release_memory`, on the thread of the context, gives the images back.
- **Speed.** The wear split of the test part at 688 x 720, layout and all, on a machine and a card both busy with other work: `worn_paint` 228 ms against the CPU's 495, `anodised` 192 against 311, `plastic` 159 against 300, `scorched_tps` (its flow on the CPU) 256 against 448: the best of six, after a first bake of 390 to 1470 ms that compiles the shaders.

`patina_webgl2_tests` compares it with the CPU, and with ANGLE under WebGL's rules where that is installed. In a browser (the package below) it gives the processor's textures too: at most 1 texel in 600 differs, by 1. `-DPATINA_WEBGL2=OFF` builds without it.

## In a page

`wasm/` makes the library a WebAssembly module with a small JavaScript package round it: `patina.wasm`, `Patina.mjs` and its types. It bakes a mesh in WebGL2, and gives what an editor needs (the types of stages, a material's stages, their graph) as plain data. It shows nothing itself: a page, like an engine, has its own repository.

```sh
cmake -S . -B build-wasm -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/wasi-sdk.cmake    # fetches wasi-sdk; -DWASI_SDK_PREFIX=... for one installed
ninja -C build-wasm && ctest --test-dir build-wasm    # build-wasm/package; the test needs Node
```

[wasi-sdk](https://github.com/WebAssembly/wasi-sdk) 25's C++ library has no exceptions, so `wasm/Exceptions.cpp` has the little of it that Patina needs. There are no threads (a page has them only with headers that many servers can't send). On the processor it bakes the same bytes as a native build.

## Build

```sh
cmake -S . -B build -G Ninja && ninja -C build && ctest --test-dir build
```

Each [release](https://github.com/helpsl/Patina/releases) has the JavaScript package (`helpsl-patina-1.2.3.tgz`) and a zip for each platform: the static library, its headers, its CMake package and the tools `patina_bake` and `patina_bench`. Those for macOS and Android bake on the processor; the Linux tools start from Ubuntu 24.04 (glibc 2.39) on. Publishing a release with a tag `v1.2.3` builds and attaches them (`.github/workflows/build.yml`), and changes reach `main` by pull request, built and tested on every platform first.

Embedded with FetchContent, only the `Patina` library builds. The tools and tests build only when Patina is the top-level project.

Or from a release's zip, unpacked, with nothing of Patina's to build:

```cmake
find_package(Patina REQUIRED)   # -DPatina_DIR=<the zip's folder>/lib/cmake/Patina
target_link_libraries(engine PRIVATE Patina::Patina)
```

The library can go into a shared library that a host loads, such as a plugin (`tests/plugin` is one, built from each zip before it is released).

## How long bakes take

`patina_bench`, in `bin` of each desktop release's zip, bakes the same parts on the CPU, in WebGL2 (on Linux) and on Vulkan by turns. It names the cards, and prints how long each took and its slowest stages:

```sh
patina_bench                                   # five materials at 0.5 mm
patina_bench -texel 0.004 old_paint            # others; -rounds N for more bakes of each
patina_bench -pace 4 1                         # Vulkan as with patina_set_gpu_pace(4, 1), and its longest submission
```

## Smart materials

A material is JSON. The built-in ones are in `materials/` and are compiled into the library:

- `worn_paint`: painted metal, chipped along the edges, grimy in the corners and rubbed through where hands rest;
- `bare_metal`: brushed aluminium, polished on the edges, hazed by fingers, scratched;
- `anodised`: dyed anodised aluminium, worn through to bright metal on the edges and under hands;
- `rubber`: grips and cable jackets, polished and darker where worked, scuffed, dusty in crevices;
- `plastic`: moulded, a fine grain, stress-whitened edges, glossy where handled;
- `fabric`: a woven sleeve (cable braid, webbing), threads over and under, fuzzed edges;
- `scorched_tps`: black heat-shield coating, glazed in streaks along the airflow, sooty where they end, eroded edges;
- `tape_wrap`: cloth or vinyl tape wound in a spiral round a cable loom: each turn overlapping the last, its edge a raised step catching the light with grime in the groove under it, the turns a little different in shade, creased and lumpy. Needs a swept part's UVs (u round the cable, v along it) and the cable's radius.

A material has these parts:

- **`params`**: numbers or colours `[r, g, b]` (linear), with defaults. A part's settings override them by name.
- **`generators`**: maps drawn before the layers, each under its own `name`:
  - `scratches`: fine strokes, with an `amount` (parameters only) and a `density` per texel. A deep one is `width` wide in its middle, in metres (0.0002 if not given), and each covers a texel by the area: hairlines are faint, and as strong at any texel size.
  - `exposure`: how open each texel is toward a `direction`, 1 open and 0 shut in. It is the share of `rays` (default 32), spread evenly over a cone of half angle `cone` (degrees, default 30), that leave the surface and hit nothing within `reach` metres (default 1). The direction is `"up"`, `"rain"` or `"sun"` (the scene's weather), `[x, y, z]` (scene space), or `"normal"`: the hemisphere round the texel's normal, cosine weighted, which is ambient occlusion. Every texel casts the same rays, so the map is smooth, not noisy. A short reach separates a console's top from the shelf under it even inside a closed cabin.
  - `facing`: the cosine between the texel's normal and a `direction` (as for `exposure`, but not `"normal"`), from -1 to 1.
  - `flow`: water running down the part. Drops start over the surface, `seeds` per square centimetre (default 4) where the per-texel `source` is 1 (for rain, an exposure toward it). They run downhill (against the weather's up, across the surface, or along a `direction` given as for `facing`: airflow for scorch streaks), wandering by `meander` (default 0.3), and dry out over `length` metres (default 0.1). A drop pools and stops on a level face (spreading over `spread` metres, default 4 mm), and hangs and drips off an underside, landing lower on the part if anything is there. It draws two maps: `<name>`, the water that passed (trails `width` metres wide, default a texel), and `<name>Deposit`, what it left where it slowed, pooled or dripped. Both are 0 to 1. The water is added up as integers, so the maps are the same whatever order the threads run in; on the card, where all the drops go a few steps at a time together, too. Drops run on the part only; water from the parts above it does not arrive yet.
  - `flecks`: dots, `amount` per square centimetre (parameters only, default 1) where the per-texel `density` is 1, from `size: [smallest, largest]` metres across (default 0.5 to 4 mm, mostly small). With a `smear` (0 to 4) each is drawn out that many times longer again along a `direction` (as for `facing`) across the surface, and some throw satellite droplets ahead. Coverage 0 to 1. For spatter, make the density an exposure toward where it comes from.
  - `branches`: stems that start somewhere, wander, fork, and fork again, like lightning: frost, cracks, roots, veins. `amount` a square centimetre (parameters only, default 1) start where the per-texel `source` is 1, and set out away from where the source is (down its slope, over about 2 mm), along a `direction` (as for `facing`), or any way where it has no slope. One that comes to where another was first stops there, with what would have grown from it: none cross. `imperfections`, per texel 0 to 1 (scratches, pits, dirt: any map), are where they fork and what they turn to and run along, by `follow` (0.7; at 1 none forks without one). `growth`, per texel 0 to 1, is how fast they get on there, say how cold times how wet: slower is later, and less far, and fewer start; at 0 none does. Without the two the surface is sound, and the same everywhere. A stem is `length: [shortest, longest]` metres (default 1 to 3 cm, mostly short) with `splits` branches (6), each with `twigs` of its own (3). A branch leaves at `angle` degrees (60) and is at most `side` of what is left of what it leaves (0.5). `jagged` is how far they stray from their line at every scale (0.5; 0: smooth curves), `wander` how much they bend and how unlike each other they are (0.5; 0: an even comb), `spread` how unevenly stems set out (0.1; 1: any way), `width` a stem's where it starts, in metres (0: a texel). The map is how early each texel is reached: 1 where a stem starts, 0 at the longest's end and where none goes, so a threshold from 1 down to 0 makes them grow. A second map, `<name>Cover`, is how often the texel is covered, 0 to 2: the exact area each piece shares with it, added up, so a line much finer than a texel is there, faintly, and where they lie over each other there is more. They stay on the face they start on, as scratches do.
  - `blur`: a per-texel `source` averaged over the surface within `radius` metres (default 5 mm), across the charts' seams and round edges but not into faces turned away. A painted mask blurred and taken from itself is overspray; a blurred mask is a softer one. Where the radius is 12 texels or more it is worked out from a point for each square of texels (2, 4, 8... across, so that the radius is 6 to 12 of them), and costs no more however wide it is.

Drips are a `flow` started where paint gathers (a top edge, from `convex` and a `facing` up), with a short `length` and no `meander`.
- **`let`**: values worked out per texel, in order. Each can use the ones before it. `"speck, bigSpeck": "specks(...)"` names both halves of a pair.
- **`layers`**: painted bottom to top. Each sets `albedo`, `roughness`, `metalness` and `height`, either outright (`"albedo": "$paint"`) or blended over what is below through a mask (`"roughness": {"to": 0.45, "mask": "rub"}`).
  - `height` is in metres, raised positive.
  - `transmission` and `haze` are for a host that asks for the light let through (see [below](#the-light-it-lets-through)).
  - When a material sets a height, the bake also gives a tangent-space normal map from its slopes: x along u, y along v, RGB = n × 0.5 + 0.5, at the albedo's size.
  - `worn_paint` uses 150 µm of paint over 50 µm of primer. Chips step down through both, and scratches cut into the paint.
- **`stock`**: for a material that is a solid, not a coat: stone, wood, a laminate, a casting, a printed part. The part is then cut from a block, a log or a build, and the pattern is that of the place it was cut from, so it runs on over edges, into holes and across a broken face. `{}` or its defaults for the four parameters it adds, which a part's settings override like any other:
  - `stockAt` (`at`, default `[0, 0, 0]`): where in the stock the part's own origin was, in metres. Parts cut side by side from one block: their offsets apart. From somewhere else in it: anything.
  - `stockAxis` (`axis`, `[0, 0, 1]`): the stock's axis, as a direction in the part: up through beds, plies or build layers, along a log, across a slate's cleavage.
  - `stockAlong` (`along`, `[1, 0, 0]`): the stock's x, as a direction in the part (square to the axis; what isn't is taken off).
  - `stockScale` (`scale`, `1`): metres of stock to a metre of part.

  The frame is the part's own, not the scene's: moved, a part keeps its pattern, and identical parts share a bake unless they ask for different places in the stock. Nothing in it reads the part's seed.
- **`samples`**: 1 (the default) to 4: the lets and layers are worked out at that many points across each texel, each way, and averaged. For a pattern finer than the texels. The time goes up with its square.
- **`images`**: images the host gives, by name, for the expressions to read: a decal, a mask, a scan. `{"logo": {}}` is of colours in sRGB, clear all round; `"linear": true` has numbers, not colours, and `"repeats": true` goes on over and over. They are averaged over the texel, however far they are shrunk. A decal on the faces that look along z:

  ```json
  "images": {"logo": {}},
  "layers": [{"albedo": {"to": "image(logo, position.x, position.y, 0.06)", "mask": "imageCover(logo, position.x, position.y, 0.06) * smooth(0.5, 0.9, normal.z)"}}]
  ```

  The host gives the pixels with the part (`PatinaPartDesc`'s `images`, `Look::images` in C++, `images` in JavaScript's options), and they are in its key. One that isn't given is clear. An image can't go on across a texture that repeats.
- **`debug`**: up to three lets, shown in the masks texture as R, G and B.

The expressions can use:

- numbers and `$parameters`;
- the maps `convex`, `crease`, `broadConvex`, `occlusion`, `contact` and the generators' maps (a `flow` adds `<name>` and `<name>Deposit`, `branches` `<name>` and `<name>Cover`);
- `position` and `normal` (scene space, metres), with `.x .y .z`;
- `uv`, the distance over the texel's face in metres, with `.u .v`: the mesh's own UVs, before the atlas (with v along a cable's whole length, bands round it line up from face to face);
- `below`, the channel so far, in a layer;
- `+ - * /` and parentheses;
- `smooth(e0, e1, x)`, `mix(a, b, t)`, `clamp01`, `min`, `max`, `abs`, `sqrt`, `pow`, `floor`, `sin` and `cos` (radians);
- `fbm(frequency, octaves, salt [, sx, sy, sz])`, value noise at the texel's position with the axes optionally scaled;
- `specks(cell, density, salt)`, scattered chips as a pair (depth, big);
- `image(name, x, y, width)`, the colour of an image of the host's laid `width` metres across, at `x` and `y` metres from its middle (y up), and `imageCover(...)`, the same arguments, its alpha, 0 outside it (see `images`).

With a `stock` there are also `stock` (the texel's point in it, metres) and `stockNormal` (its normal there). These functions take any point, so what happened to the stuff last is undone first: a fault is a shift of the point by a value of its own per side, a fold is a shift that varies smoothly, and what is older is looked up at the shifted point. `salt` is a number that tells one pattern from another.

- `vec(x, y, z)`, `dot(a, b)`, `atan2(y, x)` (radians);
- `wave(p, fx, fy, fz)`: a cosine, -1 to 1, of that many cycles a metre along each axis at the point `p` (it needs no stock: `position` will do), faded to 0 where the texels can't hold it. Use it for threads, ribs and grooves: a `sin` finer than two texels a cycle bakes moire;
- `line(d, width [, rate])`: how much of the texel a line `width` metres across covers, 0 to 1, its middle `d` metres away; `inside(d [, rate])`: how much of it is on the near side of an edge, `d` metres off (over 0 on the near side). Worked out, not sampled: a joint, vein or rim finer than a texel is there faintly instead of in dashes, as much of it at any texel size, for the price of one sample. `d` is what `grainEdge(...)`, `min(up, 1 - up) * thickness` of a `layers`, or any distance gives. `rate` (1) is how fast `d` grows along the surface: for beds along the unit vector `z`, `sqrt(1 - pow(dot(z, stockNormal), 2))`. They need no stock;
- `noise(p, frequency, octaves, salt)`: `fbm` at the point `p`, 0 to 1, its octaves faded where the texels can't hold them (as if `p` moved as the texel does);
- `rand(x, salt)`: a value 0 to 1 of its own for each whole number `floor(x)`: a layer's tone, a grain's (`rand(id * 9973, salt)`);
- `layers(z, thickness, vary, salt)`: layers laid one on another along `z`, `vary` 0 all alike to 1 very uneven, as (index, how far up it 0 to 1, its thickness): beds, plies, build layers, and with a radius for `z`, growth rings;
- `grains(p, size, salt [, start [, sx, sy, sz, facet]])`: crystals grown from a nucleus in each cell `size` across until they meet, as (`edge`: metres to the next grain, about; `time`: when it reached `p`, metres; `id`: its own number, 0 to 1). `start` spreads the times they begin (in sizes). With `sx sy sz` (each up to 1) and `facet`, each lies its own way round and grows at those speeds along its axes, as an ellipsoid (`facet` 0) or a flat-faced box (1). Where `time` is under a limit they stand apart: crystals in a melt, bubbles, pores, pebbles, shells. The bands where `edge` is small are cracks or veins between pieces;
- `grainPoint(...)`, the same arguments: `p` from its grain's nucleus, along the grain's own axes: for zones, shells, and a pore's true depth below a cut;
- `grainEdge(...)`, the same arguments: metres to the grain's border along the surface, near it (`edge` is less where two grains meet at a slant, so a limit on it is a joint of uneven width): `line(grainEdge(stock, 0.01, 3), 0.0004)` is a joint 0.4 mm wide everywhere.

The expressions are evaluated in float, one operation at a time, in the order they are written, but for two things done when they are read: what is made of numbers alone becomes its number, and a colour times several numbers has the numbers multiplied first.

### The library

`materials/library` has 53 more, compiled in like the others (`-DPATINA_LIBRARY=OFF` leaves them out; embedded, they are out unless asked for): stones, woods, laminates, castings, printed parts, foams, ice, outdoor panels, things aged for decades, cloths, foils, tapes, and finishes whose colour goes with the angle. Most of the first are solids, with a `stock`.

`catalogue.json` (`patina_catalogue`) goes with them, for whatever lets a person choose: the materials by group, each one's named presets (a description and the parameters to set: marble's `carrara`, wood's `walnut`), and two things for a renderer that no texture says, the index of refraction and how far light spreads inside, in metres for red, green and blue. They are hints from general knowledge, not measurements. [SOURCES.md](materials/library/SOURCES.md) says what the patterns are based on.

### Clear films: colour by angle

A film a few hundred nanometres thick over a surface colours what it reflects, and the colour changes with the angle: heated or anodised titanium, oil, pearl, a coated lens. A material has one with `film` at its root, and two channels in its layers:

```json
"film": {"index": 2.4, "least": 0, "most": "$thickest"},
"layers": [
  {"albedo": "$metal", "metalness": 1, "film": 1, "filmThickness": "mix(0, $thickest, heat)"},
  {"film": {"to": 0, "mask": "rubbed"}}
]
```

`film` is how much of it there is, 0 to 1, so wear can rub it off; `filmThickness` is in nanometres. They come out as an image of their own (`PATINA_FILM`: R how much, G the thickness from `least` to `most`), and `patina_film_look` gives the three numbers. That is what glTF's `KHR_materials_iridescence` takes: the image as both `iridescenceTexture` and `iridescenceThicknessTexture`, `index` as `iridescenceIor`, `least` and `most` as the thickness limits. The colour itself is the renderer's to work out, since it depends on the view. A material without `film` has no such image, and costs nothing more.

A film goes with a runtime detail too (`"detail": true` in the smart block), which has the pbr image's R and A as it does without one. A chip layer that the renderer cuts can say what it has of the film (`film`, 0 unless given, and `filmThickness`, in its entry under `detail`), and the scratches of a `fineDetail` how much of it they leave (`film` under `scratch`, 1 unless given): `patina_detail_look` gives both. In the library, `titanium_heat` and `anodised_titanium` are scratched through their oxide this way, and `stainless_heat` is brushed.

### The light it lets through

With `"transmission": true` in the smart block, a bake also says how much of the light behind the surface comes through it, so dirt, scratches, frost or dust can be laid over something lit or clear: `PATINA_TRANSMISSION`, R how much goes straight on (1 where glass is clean), G how much goes on scattered. What is left of 1 it stops: grime stops light, grease and frost scatter it. Both can be filtered and shrunk like any image.

It works with any material and growth. What a layer paints stops all light where its albedo's mask is 1, unless the layer says how much gets through (`transmission`, 0 to 1) and how much of that is scattered (`haze`, 0 to 1). A clear material begins with a layer of `"transmission": 1`, as `used_glass` does; those after it say what they take:

```json
{"name": "grease", "albedo": {"to": "$grease", "mask": "greasy"}, "transmission": {"to": "0.9 * below", "mask": "greasy"}, "haze": {"to": "max(below, 0.7)", "mask": "greasy"}}
```

A `growth` stage has both too, as plain expressions of what it is where it covers; dust, frost and limescale let some light through, and the others none. What the renderer draws itself (the runtime `detail`, the mask of a split bake) isn't in the image; the scratches of a `fineDetail` say what they do to the light (`transmission`, the share they let on, 1 unless given, and `haze`, the share of what went straight on that they scatter, 0 unless given, both under `scratch`), and `patina_detail_look` gives it. `used_glass` has its scratches and lint that way, for panes baked at a millimetre a texel or more. A part that doesn't ask has the key it always had.

### Heights

With `"height": true` in the smart block, a bake also gives the heights its normals come from: `patina_baked_height`, one image of 16 bits a texel, in metres along the normal (outward is more; 0 is the mesh itself), with the least and the most of the part (`least + value / 65535 * (most - least)`). A split bake's variant has them in the same range, so a renderer can blend the two. A material that sets no height has none; nor has a part baked for a `fineDetail` that leaves the height to the renderer.

### Textures that repeat

A wall, a floor or a cliff is too large for a texture of its own. `patina_bake_repeating` (in C++ `BakeRepeating`, in a page `bakeRepeating`) bakes a material as a square, so many metres along a side, each edge of which goes on from the opposite one: albedo, roughness and metalness, normals, and the heights and the film if there are any. It is the intrinsic bake of a flat part: nothing in it hangs on where it is placed (but `up`, below), and it has no edges to wear.

Nothing is blended or mirrored at the edges; the patterns themselves are fitted to the square. Every noise, grain, layer, wave, fold and stitch goes into it a whole number of times, for which it is made a little larger or smaller, and what runs aslant is turned a little. So the larger the square is beside what is in it, the less it differs from the material on a part: something as large as the square itself can be stretched by half, a grain of a millimetre by nothing to speak of. What is more than twice as large as the square is even in it.

What hangs on the distance from an axis or a place has no way to repeat, and such a material is refused with the expression that asks for it: growth rings (`wood`), windings (`laminate`), rounds of a print (`printed`), a heat tint round its middle (`stainless_heat`), and also `sandstone` (its beds each lean their own way) and `tape`. Branches, and so frost, can't yet. A material's own parameters may leave out what can't.

**Three sides.** A tile faces an axis of the part (`PATINA_FACING_X`, `_Y`, `_Z`; in a page `facing: 'x'`). The three of a material are cut from the same stock, for a cliff or a cave textured from three sides: beds are level on both walls and seen from above on the floor, and wood shows its end on one of the three. Growths go on over a tile as on a part; for those that settle, as dust and moss do, say which way is `up`, and a floor has them, a wall few and a ceiling none.

### Sub-flows

A pattern worth having twice is a sub-flow: stages with inputs and outputs, used by its name wherever a stage's type goes. The built-in ones are in `materials/library/subflows`; a material can have its own beside its `stages`, which go before a built-in of the same name:

```json
{"name": "bench",
 "library": {
   "rubbed": {
     "description": "Worn where it is handled.",
     "inputs": {"amount": {"default": 1, "description": "how much", "least": 0, "most": 2}, "noise": "fbm(45, 3, 2)"},
     "stages": [{"type": "value", "name": "hand", "expression": "contact * $amount"}],
     "outputs": {"mask": "smooth(0.15, 0.7, hand) * (0.6 + 0.4 * noise)", "raw": "hand"}}},
 "stages": [
   {"type": "chipped_paint", "name": "coat", "paint": [0.1, 0.2, 0.3], "where": "0.5 * contact"},
   {"type": "rubbed", "name": "worn", "amount": 1.4},
   {"type": "layer", "name": "shine", "roughness": {"to": 0.3, "mask": "worn"}}]}
```

- **Inputs** are numbers, colours (`[r, g, b]`) or expressions, given or left at their default. Inside, `amount` and `$amount` are the same. A stage's own number (a blur's `radius`) can be `"$name"` if that input is a number.
- **Outputs** are read by the stage's name: the first is `worn`, the others `worn_raw`. Its layers are painted where it stands in the list.
- Sub-flows can use others, but not themselves, and the same one can be used many times: each has stages of its own.
- They cost nothing by themselves. Before it is baked a material is written out as plain stages (`patina_material_stages` keeps it as it was written), and what nothing reads is left out.

`patina_subflows` lists them as `patina_stage_types` lists the stages, and `SubflowTypes()` in C++.

The built-in materials are made of them, so any of their patterns is there for another. There are looks (`chipped_paint`, `brushed_metal`), wear (`edge_wear`, `hand_wear`, `grime`, `scratched`, `chips`, `rubbed_off`), masks that say where (`tops`, `corners`, `runs`, `patches`, `spot`), patterns that paint nothing (`dendrites`, `facets`, `wood_grain`, `bedding`, `plain_weave`, `film_waves`, `ropes`, `stones`), loose ground (`broken_stone`, `soil`) and growths.

**A library** is what a project's materials share: sub-flows and whole materials by name, each as in a material's own `library`. A part's settings give it, as JSON or as a file beside the materials:

```json
{"material": "bench.json", "library": "library.json"}
```

- Its names are types of stages for the materials and the growths, and the part's `material` can be one of them.
- The nearest goes first: the material's own, then the library's, then the built-in ones. One called `edges` is so used by every sub-flow with `edges` in it, but built-in materials stay as they are.
- Change an entry, and what uses it changes. Only what a material uses is in its key, so the others aren't baked again.

**A whole material is a stage too**, over whatever is under it: a built-in one by its name, or one of the material's own `library` (any with `params`).

```json
{"name": "taped",
 "params": {"tone": [0.1, 0.25, 0.4]},
 "stages": [
   {"type": "rock", "name": "stone"},
   {"type": "worn_paint", "name": "painted", "paint": "$tone", "where": "smooth(0.4, 0.65, fbm(25, 4, 3))"},
   {"type": "layer", "name": "wet", "roughness": {"to": 0.1, "mask": "0.5 * painted"}}]}
```

- **`where`** is where it goes, 0 to 1 (1, everywhere, if not given), and is what its name reads as after it. Its parameters are the other inputs.
- It is painted by itself and then put over what is there, so a soft edge is a mix of the two finished materials. It lies on what is under it: the heights add up, and light goes through both.
- What it needs comes along: its film, its stock and its images, where the material under it has none of its own. A stock is shared: both were cut from one block. Its placement mask is baked in, and the runtime `detail` of either is left out.
- In plain stages it is a layer with `"fresh": true`, which starts a look of its own, and one with `"over"`, which puts that look where it says. They can be written by hand too.

### Growths

Mould, frost, limescale, moss, lichen and dust are sub-flows that end in a `growth` stage. So a material can have any number of them, each told where:

```json
{"conditions": {"wetness": 0.6, "light": 0.6, "days": 1500, "surfaceTemperature": 14,
                "spots": [{"at": [0, 0.1, 0], "radius": 0.05, "wetness": 1}]},
 "stages": [
   {"type": "layer", "name": "stone", "albedo": "vec(0.4, 0.4, 0.38)", "roughness": 0.8},
   {"type": "tops", "name": "up"},
   {"type": "runs", "name": "water"},
   {"type": "moss", "name": "above", "where": "up"},
   {"type": "moss", "name": "below", "where": "1 - up", "amount": 0.3, "seed": 2},
   {"type": "limescale", "name": "marks", "where": "water_left", "wetness": 1}]}
```

- **`where`** is any mask, 0 to 1: the lower it is, the later it gets there, and at 0 never.
- **`amount`**, 0 to 1, is how far it has got. Left out, the conditions say.
- **`seed`** gives another pattern, for two of the same.
- **`conditions`** are plain numbers; where they come from is the host's affair: `surfaceTemperature` and `airTemperature` (degrees C), `humidity`, `wetness`, `light` and `nutrient` (0 to 1), `days`, `airflow` (m/s). With none given `days` is 0, and nothing grows. Inside a spot some of them differ, fading out to its radius (metres, in the frame the part is baked in); one with a `facing` (`[x, y, z]`) is only on what faces that way, so it doesn't come through a thin sheet. A growth can be told its own, as `marks` is told its `wetness`.
- Any stage can read a condition by its name, and `dewPoint`, `frostPoint` (from the air's temperature and humidity) and `surfaceHumidity` (the air's, at the surface's temperature).

A `growth` stage takes `arrival` (at each texel, the amount at which it gets there; 1: never), `where`, `amount`, `soft` (how gradually), its `albedo`, `roughness` and `metalness`, `thickness` and `thickest` (metres). It can read `grown`, how long ago it arrived, and how the material under it is: `underAlbedo`, `underRoughness`, `underMetalness`, `underHeight`.

A part's settings can add them to any material without changing it:

```json
{"material": "marble", "growths": [{"growth": "limescale", "hardness": 0.8}], "conditions": {"wetness": 0.6, "days": 400}}
```

- **`growths`** are baked into the part's own images, one over the other.
- **`growth`** (one) is baked by itself instead, over everything else the block says, for an amount that changes while it is watched. Its albedo, pbr and normal are the growth's own look everywhere, and `PATINA_GROWTH` says when it arrives (R) and how thick it gets (G). `patina_growth_look` gives `amount`, `soft` and `thickest`. The renderer covers the part with it, and needs no other bake to change the amount:

```glsl
float cover = smoothstep(arrival, arrival + soft, amount);   // arrival: the growth image's R
albedo = mix(albedo, growthAlbedo, cover);                   // and so roughness, metalness, the normal; a film: * (1 - cover)
float raised = cover * thickness * thickest;                 // metres, for a host that adds shape
```

A part without growths has the key it always had, and a condition nothing reads changes nothing. The runtime `detail` is left out of a part that something grows on, since the renderer would draw it over the growth; any other sub-flow leaves it, and its expressions can read what the sub-flows make.

## A material as stages

`include/patina/stages.hpp` has a material as a chain of plain structs, one per stage: `Scratches`, `Exposure`, `Facing`, `Flow`, `Flecks` and `Blur` draw a map, `Value` works something out per texel, `Layer` and `Mask` paint. Each reads only what comes before it. The chain, and the JSON above, are two ways to write the same material, and give the same bytes.

```cpp
MaterialChain c{.name = "scuffed", .params = {{"paint", {0.4f, 0.1f, 0.1f}}}};
c.stages = {{"scratch", stage::Scratches{.density = "0.2 + contact"}},
            {"worn", stage::Value{"smooth(0.1, 0.4, convex) + scratch"}},
            {"paint", stage::Layer{.albedo = {"$paint"}, .roughness = {"0.6"}}},
            {"metal", stage::Layer{.albedo = {"0.8", "worn"}, .metalness = {"1", "worn"}}}};
Material m = c.compile();
```

Nothing in it knows what shows or edits it. For that there are three descriptions, from C++ or, as JSON text, from C:

- **What stages there are** (`StageTypes()`, `patina_stage_types`): each type's properties with their kind, default, limits, choices and a description. An engine can register a component for each from this, an editor build its form. The same table reads, checks and writes a stage, so it can't fall behind.
- **A material's stages** (`MaterialChain::json()`, `patina_material_stages`): `{"name", "params", "stages": [{"type": "scratches", "name": "scratch", "density": "0.2 + contact"}, ...]}`. That text is a material too: a file, or, for one being edited, straight in the smart block (`"material": {...}`).
- **Its graph** (`MaterialChain::graph()`, `patina_material_graph`): a node for each stage with its settings, outputs and parameters, and an edge for each thing read, from the output to the property that reads it (`chipMetal` to `metal`'s `albedo.mask`). Two nodes are always there: `surface`, the maps measured on the solid, and `material`, the end. Layers are linked in turn by `below`.

A stage that draws a map can read maps and parameters, not values: maps are drawn whole, before the values are worked out texel by texel. A stage that names something after it, or a number outside its limits, is refused with the stage's name.

## One part, from the command line

`patina_bake` bakes a single part with no scene around it. It reads an OBJ with a group per face of the solid, with UVs measured as distance over the face. It writes the textures as PAM, plus the mesh again with the atlas's UVs.

```sh
patina_bake part.obj out/part --scale 0.001 --texel 0.0025 --paint 0.56 0.54 0.49
```

- `--material` takes a built-in's name or a `.json` file.
- Any `--<name>` sets one of the material's parameters.
- `--up`, `--rain` and `--sun x y z` point the weather (each toward where it comes from; default +Y). The part alone is all its exposure rays can hit.
- `--masks` bakes the material's debug values in place of the paint. For `worn_paint` these are R for edges, G for enclosure and B for hands.

## Licence

Copyright 2026 Lawrence Helps. Under the Apache License 2.0: see [LICENSE](LICENSE).
