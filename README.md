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

There are no dependencies. The caller brings the meshes and encodes the images. A host's plugin does both for a whole scene: it finds the worn parts, their poses, the contact spheres and the weather (a `Weathering` component), and the host keeps the textures as `.basis` files. A part's wear reads nothing of the other parts, so it is easy to predict and a part is baked again only when it, its material or a contact over it changes.

## C API and host plugins

`include/patina/patina.h` bakes one part from plain C (`patina_bake_part`): its mesh, pose, contacts, focus, weather and smart block in; the part laid out in its atlas and the RGBA images out. `patina_part_key` gives a key for everything that bake reads (the code, the material, the part, its pose and the contacts that reach it), so a host that keeps its bakes redoes only the stale ones. Hosts use it through thin adapters that live with the host, not here: a host's (`patina_gem.so`) is in a host's repo, `src/plugins/patina`. It bakes the wear of a scene's parts once the scene has settled and keeps it in a host's data folder with each part's key. On load it bakes again only what has changed, and a part edited live gets new wear. Beside it in the host, `wear_contacts` is a Luau script plugin that draws each `WearContact` (`{"radius", "strength"}`, in its entity's units) as a helper for authoring them: a translucent sphere at the radius coloured by strength, with rings at the radius and at half strength. H shows and hides it; it is never saved.

## Build

```sh
cmake -S . -B build -G Ninja && ninja -C build && ctest --test-dir build
```

Embedded with FetchContent, only the `Patina` library builds. The tools and tests build only when Patina is the top-level project.

## Smart materials

A material is JSON. The built-in ones are in `materials/` and are compiled into the library:

- `worn_paint`: painted metal, chipped along the edges, grimy in the corners and rubbed through where hands rest;
- `bare_metal`: brushed aluminium, polished on the edges, hazed by fingers, scratched;
- `anodised`: dyed anodised aluminium, worn through to bright metal on the edges and under hands;
- `rubber`: grips and cable jackets, polished and darker where worked, scuffed, dusty in crevices;
- `plastic`: moulded, a fine grain, stress-whitened edges, glossy where handled;
- `fabric`: a woven sleeve (cable braid, webbing), threads over and under, fuzzed edges;
- `scorched_tps`: black heat-shield coating, glazed in streaks along the airflow, sooty where they end, eroded edges.

A material has these parts:

- **`params`**: numbers or colours `[r, g, b]` (linear), with defaults. A part's settings override them by name.
- **`generators`**: maps drawn before the layers, each under its own `name`:
  - `scratches`: fine strokes, with an `amount` (parameters only) and a `density` per texel.
  - `exposure`: how open each texel is toward a `direction`, 1 open and 0 shut in. It is the share of `rays` (default 32), spread evenly over a cone of half angle `cone` (degrees, default 30), that leave the surface and hit nothing within `reach` metres (default 1). The direction is `"up"`, `"rain"` or `"sun"` (the scene's weather), `[x, y, z]` (scene space), or `"normal"`: the hemisphere round the texel's normal, cosine weighted, which is ambient occlusion. Every texel casts the same rays, so the map is smooth, not noisy. A short reach separates a console's top from the shelf under it even inside a closed cabin.
  - `facing`: the cosine between the texel's normal and a `direction` (as for `exposure`, but not `"normal"`), from -1 to 1.
  - `flow`: water running down the part. Drops start over the surface, `seeds` per square centimetre (default 4) where the per-texel `source` is 1 (for rain, an exposure toward it). They run downhill (against the weather's up, across the surface, or along a `direction` given as for `facing`: airflow for scorch streaks), wandering by `meander` (default 0.3), and dry out over `length` metres (default 0.1). A drop pools and stops on a level face (spreading over `spread` metres, default 4 mm), and hangs and drips off an underside, landing lower on the part if anything is there. It draws two maps: `<name>`, the water that passed (trails `width` metres wide, default a texel), and `<name>Deposit`, what it left where it slowed, pooled or dripped. Both are 0 to 1. The water is added up as integers, so the maps are the same whatever order the threads run in. Drops run on the part only; water from the parts above it does not arrive yet.
  - `flecks`: dots, `amount` per square centimetre (parameters only, default 1) where the per-texel `density` is 1, from `size: [smallest, largest]` metres across (default 0.5 to 4 mm, mostly small). With a `smear` (0 to 4) each is drawn out that many times longer again along a `direction` (as for `facing`) across the surface, and some throw satellite droplets ahead. Coverage 0 to 1. For spatter, make the density an exposure toward where it comes from.
  - `blur`: a per-texel `source` averaged over the surface within `radius` metres (default 5 mm), across the charts' seams and round edges but not into faces turned away. A painted mask blurred and taken from itself is overspray; a blurred mask is a softer one. It costs about (radius / texel)² per texel, so keep it to millimetres.

Drips are a `flow` started where paint gathers (a top edge, from `convex` and a `facing` up), with a short `length` and no `meander`.
- **`let`**: values worked out per texel, in order. Each can use the ones before it. `"speck, bigSpeck": "specks(...)"` names both halves of a pair.
- **`layers`**: painted bottom to top. Each sets `albedo`, `roughness`, `metalness` and `height`, either outright (`"albedo": "$paint"`) or blended over what is below through a mask (`"roughness": {"to": 0.45, "mask": "rub"}`).
  - `height` is in metres, raised positive.
  - When a material sets a height, the bake also gives a tangent-space normal map from its slopes: x along u, y along v, RGB = n × 0.5 + 0.5, at the albedo's size.
  - `worn_paint` uses 150 µm of paint over 50 µm of primer. Chips step down through both, and scratches cut into the paint.
- **`debug`**: up to three lets, shown in the masks texture as R, G and B.

The expressions can use:

- numbers and `$parameters`;
- the maps `convex`, `crease`, `broadConvex`, `occlusion`, `contact` and the generators' maps (a `flow` adds `<name>` and `<name>Deposit`);
- `position` and `normal` (scene space, metres), with `.x .y .z`;
- `uv`, the distance over the texel's face in metres, with `.u .v`: the mesh's own UVs, before the atlas (measured over each face; a sweep's v runs along its whole path, so bands round a cable line up face to face);
- `below`, the channel so far, in a layer;
- `+ - * /` and parentheses;
- `smooth(e0, e1, x)`, `mix(a, b, t)`, `clamp01`, `min`, `max`, `abs`, `sqrt`, `pow`, `floor`, `sin` and `cos` (radians);
- `fbm(frequency, octaves, salt [, sx, sy, sz])`, value noise at the texel's position with the axes optionally scaled;
- `specks(cell, density, salt)`, scattered chips as a pair (depth, big).

The expressions are evaluated in double precision, one operation at a time, in the order they are written.

## One part, from the command line

`patina_bake` bakes a single part with no scene around it. It reads an OBJ: a group per face of the solid, with UVs measured as distance over the face. It writes the textures as PAM, plus the mesh again with the atlas's UVs.

```sh
patina_bake part.obj out/part --scale 0.001 --texel 0.0025 --paint 0.56 0.54 0.49
```

- `--material` takes a built-in's name or a `.json` file.
- Any `--<name>` sets one of the material's parameters.
- `--up`, `--rain` and `--sun x y z` point the weather (each toward where it comes from; default +Y). The part alone is all its exposure rays can hit.
- `--masks` bakes the material's debug values in place of the paint. For `worn_paint` these are R for edges, G for enclosure and B for hands.
