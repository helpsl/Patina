/* Patina's C interface: one part's smart-material textures, baked from its
 * mesh, for any host (an engine's plugin, an FFI binding, a page, a tool). Plain C,
 * no Patina types; the C++ API (bake.hpp) is what it calls.
 *
 * A host hands over a part as the bake sees it -- its triangles split into the
 * solid's faces (each face's UVs measuring distance over it, in the mesh's
 * units), its pose in the scene (metres), the places hands rest, the weather
 * -- and its smart block (the JSON a scene's Material carries
 * as "smart" or "wear": {"material", "texel", "focus", "normals", and any
 * other key a parameter of the material}). It gets back the part laid out in an
 * atlas (UVs 0..1, some vertices copied) and the images, 8-bit RGBA, which the
 * host encodes or uploads as it likes.
 *
 * A part's wear reads nothing of the parts round it: how enclosed a texel is
 * and what stops its exposure rays are the part itself.
 *
 * The same inputs give the same bytes, whichever host bakes the part.
 *
 * A host keeping what it bakes asks patina_part_key first: the same key, the
 * same bytes, so it bakes only the parts whose key differs from the one it
 * kept them with.
 *
 * Threads: patina_bake_part and patina_part_key may be called from any thread
 * (the bake spreads its texels over all cores itself); the results are the
 * caller's. */
#ifndef PATINA_H
#define PATINA_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PATINA_C_API 18u  /* 2: patina_part_key; 3: no neighbours; 4: mesh summaries; 5: intrinsic bakes; 6: the wear split; 7: bakes at once; 8: WebGL2; 9: stages; 10: the library, films, growths; 11: what baked a part; 12: the pace on the card; 13: heights, a film with runtime detail; 14: textures that repeat; 15: which way they face, images of the host's; 16: the light let through; 17: what a fine scratch does to it; 18: the card's memory, and the longest submission */

/* How a part is baked (PatinaPartDesc.mode). */
enum PatinaBakeMode {
  PATINA_POSED = 0,            /* where it is: its name seeds it, its focus, weather and contacts in the scene */
  PATINA_INTRINSIC = 1,        /* (C API 5) only what is its own: the same for every identical part */
  PATINA_SPLIT = 2             /* (C API 6) the wear split: the intrinsic bake, plus its placement as a variant
                                  and a mask (PATINA_VARIANT_*, PATINA_PLACEMENT_MASK) */
};

typedef struct PatinaMeshDesc {
  const float* positions;      /* 3 per vertex, the mesh's own units */
  const float* normals;        /* 3 per vertex */
  const float* uvs;            /* 2 per vertex: distance over its face, in the mesh's units */
  uint32_t vertexCount;
  const uint32_t* indices;     /* triangle list, counter-clockwise seen from outside */
  uint32_t indexCount;
  const uint32_t* faces;       /* 2 per face: first index, index count */
  uint32_t faceCount;
} PatinaMeshDesc;

/* The mesh's frame to the scene's: p' = R (s p) + t, R row-major. */
typedef struct PatinaPose {
  double rotation[9];
  double scale;
  double translation[3];
} PatinaPose;

typedef struct PatinaContact {
  double centre[3];            /* scene space */
  double radius;               /* metres */
  double strength;
} PatinaContact;

typedef struct PatinaImage {
  uint32_t width, height;
  const uint8_t* rgba;         /* rows top to bottom; NULL: none */
} PatinaImage;

/* (C API 15) An image of the host's for a material that names it ("images"), as a decal, a mask or a scan. Its expressions
 * sample it with image() and imageCover(). Colours in sRGB, unless the material has it as "linear"; the alpha is how much
 * of it there is. Those a material doesn't name are passed over, and one that isn't given is clear. Its pixels are in the key. */
typedef struct PatinaInputImage {
  const char* name;
  PatinaImage image;
} PatinaInputImage;

typedef struct PatinaPartDesc {
  const char* name;            /* seeds the noise: the same name, the same wear */
  PatinaMeshDesc mesh;
  PatinaPose pose;
  const char* smart;           /* the smart block, JSON */
  const char* materialDir;     /* where a material named by a .json file is read from; NULL: the working dir */
  const PatinaContact* contacts;
  uint32_t contactCount;
  const double* focus;         /* 3: where the part is seen from (a smart block's "focus"); NULL: none */
  const double* weathering;    /* 9: up, rain, sun (toward where each comes from); NULL: all up */
  int normals;                 /* bake a normal map even if the smart block doesn't ask (--wear-normals) */
  int mode;                    /* PatinaBakeMode. INTRINSIC: the part's intrinsic wear only, the same for every
                                  identical part: baked in its own frame (the pose's scale kept, its turn and place
                                  dropped), seeded by its mesh and material (not its name), no contacts or focus, and
                                  the generators reading the placement (Material::Impl::Placed) held at 0; a
                                  placement mask left out, its noise in the albedo's alpha. Its key reads none of
                                  the name, turn, place, weather, focus or contacts.
                                  SPLIT: that intrinsic bake (the same bytes) and, from the same measure, the
                                  placement: the weather and contacts turned into the part's frame, the variant (the
                                  whole bake with the placement, below the mask; only where some texel differs) and
                                  the mask's placement (half the texels). Its key reads the placement as the part
                                  sees it: turned copies with the weather the same way up share it. */
  const PatinaInputImage* images;   /* (C API 15) */
  uint32_t imageCount;
} PatinaPartDesc;

enum PatinaImageKind {
  PATINA_ALBEDO = 0,           /* sRGB */
  PATINA_PBR = 1,              /* linear: roughness in G, metalness in B */
  PATINA_NORMAL = 2,           /* tangent space, x along u and y along v, RGB = n * 0.5 + 0.5 */
  PATINA_MASKS = 3,            /* the material's debug values, to look at */
  PATINA_VARIANT_ALBEDO = 4,   /* SPLIT: the bake with its placement (as ALBEDO, PBR, NORMAL); none if the same */
  PATINA_VARIANT_PBR = 5,
  PATINA_VARIANT_NORMAL = 6,
  PATINA_PLACEMENT_MASK = 7,   /* SPLIT: the mask's placement, grey, half the albedo's size; none if 0 everywhere */
  PATINA_FILM = 8,             /* (C API 10) linear, none if the material has no film: R how much of it, G its thickness from
                                * the least to the most (patina_film_look): one image for glTF's iridescenceTexture and
                                * iridescenceThicknessTexture (KHR_materials_iridescence) */
  PATINA_VARIANT_FILM = 9,
  PATINA_TRANSMISSION = 10,    /* (C API 16) linear, if the smart block asks for it ("transmission": true): how much of the
                                * light behind it goes straight on in R, and how much goes on scattered in G; it stops the
                                * rest. Clean glass is 1, 0. What a layer paints stops it all, unless the material says */
  PATINA_VARIANT_TRANSMISSION = 11,
  PATINA_GROWTH = 8            /* a growth baked by itself: R when it arrives, G how thick it gets, of the thickest */
};

typedef struct PatinaBaked PatinaBaked;

/* NULL on failure, with the reason in error (if given). */
PatinaBaked* patina_bake_part(const PatinaPartDesc* part, char* error, uint32_t errorSize);
void patina_baked_free(PatinaBaked* baked);
enum {
  PATINA_FACING_X = 0,   /* u along z, v along y */
  PATINA_FACING_Y = 1,   /* u along x, v along z */
  PATINA_FACING_Z = 2    /* u along x, v along y */
};
/* (C API 15) A square of a material to be baked as a texture that repeats. */
typedef struct PatinaTileDesc {
  const char* smart;         /* a smart block as a part's ("normals", "height" and "detail" too; its "texel" and "focus" aren't read) */
  const char* materialDir;
  double metres;             /* along a side */
  uint32_t pixels;           /* along a side */
  int facing;                /* the part's axis it faces */
  const double* up;          /* 3 numbers, in the part's frame: so that dust and moss lie on a floor and not on a ceiling; NULL: nothing settles on it */
  const PatinaInputImage* images;
  uint32_t imageCount;
} PatinaTileDesc;
/* (C API 14; until 15 with its arguments one by one) Bakes one, for a surface too large to have a texture of its own: each
 * edge goes on from the opposite one. The images are read as a part's (patina_baked_image, patina_baked_height); there are
 * no vertices, and no variant or mask. The three that face x, y and z are cut from one stock, so that a surface textured
 * from three sides has its beds and grain running the right way on each. The pattern is fitted, not blended: what doesn't go
 * into the tile a whole number of times is made a little larger or smaller, and what runs aslant is turned by a little, less
 * the larger the tile. NULL with the reason in error for a material with something that can't repeat, as rings round an axis. */
PatinaBaked* patina_bake_repeating(const PatinaTileDesc* tile, char* error, uint32_t errorSize);
/* Its key, as patina_part_key is a part's. */
int patina_repeating_key(const PatinaTileDesc* tile, char key[65], char* error, uint32_t errorSize);
/* (C API 11; until 15 patina_baked_by and patina_baked_why) What baked it: "vulkan", "webgl2" or "cpu"; and by the CPU, why no graphics card did ("" if none was asked to).
 * A part that failed the card by itself, as when other programs keep it busy, has another try some bakes later. Both the
 * bake's own. */
const char* patina_baked_backend(const PatinaBaked* baked);
const char* patina_baked_fallback_reason(const PatinaBaked* baked);

/* (C API 7) How many patina_bake_part calls, each from a thread of its own, are worth having at once: more than 1
 * where parts are baked on the graphics card, whose layout, bake and reading back then overlap; 1 on the CPU, where a
 * part takes every core (calls beyond it wait). Opens the device the first time: ask on the thread that bakes. */
uint32_t patina_bakes_at_once(void);
/* (C API 7) Whether parts are baked on the graphics card, where there is one (1, as at the start), or all on the CPU (0).
 * A bake on the card holds up a frame drawn on the same one, by up to 20 ms or more: 0 while somebody is
 * playing, or a pace (patina_set_gpu_pace). The environment's PATINA_DEVICE goes before it. */
void patina_use_device(int use);
/* (C API 12; until 15 patina_card_pace) A pace for bakes beside a host that draws on the same (Vulkan) card: no submission much longer than
 * submissionMs, and the card left alone for idleMs after each, whichever bake's it is. 0, 0, as at the start: as fast
 * as it goes, in submissions of about a tenth of a second. From any thread, at any time: a part begun before is still cut as it was begun, but
 * the idle time (and none, at 0, 0) goes from its next submission on. The images are the same at any pace. The lengths
 * are worked out from what each step took before, so the first parts of a material may go over them; a step takes as long
 * as its slowest texel, so a very short submissionMs isn't kept everywhere; and the driver's own building of what rays are
 * traced in can't be cut. patina_longest_gpu_submission tells what came of it. */
void patina_set_gpu_pace(double submissionMs, double idleMs);
/* (C API 18) The longest submission of the bakes so far, in ms, by the card's own clock (0: none); with `restart` the next
 * call tells of those after this one. Each counts as soon as it is done: a host can ask every frame, and stop baking on the
 * card (patina_use_device) when they get too long for it. From any thread. */
double patina_longest_gpu_submission(int restart);
/* (C API 18) How much of the card's memory the bakes take together, in MB, and keep between them; 0, as at the start: 1536.
 * (Never more than a quarter of the card's.) What is kept is added to where a part needs more, and nothing is freed for that
 * until the limit: some drivers hold up every thread that calls them while they free much. At a pace (patina_set_gpu_pace) a
 * part that needs more than a limit set here is baked on the CPU, and what is freed goes in pieces with idleMs between them.
 * Heeded from the next part on. */
void patina_set_gpu_memory(uint32_t megabytes);
/* (C API 7) Gives back the graphics memory kept for the next bake: call it when no more parts are due soon. WebGL2's (256 MB at
 * most) only on the thread that bakes with it. */
void patina_release_memory(void);
/* (C API 7) Closes the graphics device. Call it once the last patina_bake_part has returned, before main returns or
 * exit is called: a graphics driver may still be compiling on a thread of its own, and exit takes away what that thread
 * uses (a crash). A bake after it opens the device again. */
void patina_shutdown(void);
/* (C API 8) Bakes on a WebGL2 context (or OpenGL ES 3.0; with EXT_color_buffer_float) where the graphics card isn't baked
 * on otherwise: the one current on this thread, for this thread's bakes. Best one of Patina's own: its state isn't put
 * back. `proc` finds a function by its name ("glCreateShader"); NULL: no context any more (say so before it goes). Every
 * stage stays on the card until the finished images are read back, once; those it can't draw (flow, flecks) the CPU
 * draws first. 1, or 0 with the reason in error: then the CPU does it all. */
typedef void* (*PatinaGlProc)(const char* name);
int patina_use_webgl2(PatinaGlProc proc, char* error, uint32_t errorSize);

/* A key (SHA-256, hex, NUL-terminated) for everything patina_bake_part would
 * read for the part: the bake's version (kBakeVersion in part_key.cpp: bumped
 * whenever a bake's output changes, so a key is the same on every platform
 * and build), the smart block and its material, the part, its name and pose,
 * the weather and focus, and the contacts that reach it. 0 on failure, with
 * the reason in error. */
int patina_part_key(const PatinaPartDesc* part, char key[65], char* error, uint32_t errorSize);

/* All a part's key needs of its mesh (C API 4): the mesh's own key and its
 * bounds where it is posed, with that pose. A host keeps this and lets the
 * mesh go; patina_part_key_summarised then gives the key patina_part_key
 * would (part->mesh unread), for a part still posed as summarised (0 if not:
 * summarise it again). */
typedef struct PatinaMeshSummary {
  char meshKey[65];
  double lo[3], hi[3];
  PatinaPose pose;
} PatinaMeshSummary;
int patina_mesh_summary(const PatinaMeshDesc* mesh, const PatinaPose* pose, PatinaMeshSummary* out, char* error,
                        uint32_t errorSize);
int patina_part_key_summarised(const PatinaPartDesc* part, const PatinaMeshSummary* summary, char key[65], char* error,
                               uint32_t errorSize);

/* The part laid out: its vertices are the mesh's, then the copies the layout
 * added (copiedFrom: the vertex each copies, so a host keeping more per vertex
 * -- tangents -- copies those too); uvs are the atlas's, 2 per vertex, 0..1. */
uint32_t patina_baked_vertex_count(const PatinaBaked* baked);
const float* patina_baked_uvs(const PatinaBaked* baked);
const uint32_t* patina_baked_copied_from(const PatinaBaked* baked, uint32_t* count);
const uint32_t* patina_baked_indices(const PatinaBaked* baked, uint32_t* count);
PatinaImage patina_baked_image(const PatinaBaked* baked, int kind);
/* (C API 13) The heights the normals come from, if the smart block asks for them ("height": true) and the material sets any:
 * width x height values of 16 bits in metres along the normal (outward is more, 0 the mesh itself), least + value / 65535 * (most - least). variant (SPLIT): the
 * bake's with its placement, in the same range; none where PATINA_VARIANT_ALBEDO has none. NULL: none. The bake's own. */
const uint16_t* patina_baked_height(const PatinaBaked* baked, int variant, uint32_t* width, uint32_t* height, double* least, double* most);
double patina_baked_mm_per_texel(const PatinaBaked* baked);

/* A material's smart block (its "smart" or else its "wear" member) as JSON,
 * from a material's JSON (a scene's Material component), and the material it
 * names (default worn_paint); 0 if it has none or a buffer is too small. A
 * name that is not a built-in is a .json file (PatinaPartDesc.materialDir). */
int patina_smart_block(const char* materialJson, char* block, uint32_t blockSize, char* material, uint32_t materialSize);

/* What a part looks like without its textures (while they are baked again):
 * the material's first colour parameter (its base: paint, metal, coating...)
 * and its "roughness", as the smart block overrides them, and metalness 1 if
 * that colour is named "metal", else 0. 0 if the block can't be read. */
int patina_flat_look(const char* smart, const char* materialDir, double rgb[3], double* roughness, double* metalness);

/* The renderer's half of the material's runtime detail layer, if the smart
 * block asks for one ("detail": true) and its material has one: each chip
 * layer as drawn (layer k's field is in the pbr texture's R, then A) and the
 * noise to tile (octave groups). 0: none. */
typedef struct PatinaDetailLook {
  uint32_t layerCount;           /* 1 or 2 */
  double albedo[2][3];           /* linear */
  double roughness[2], metalness[2];
  uint32_t noiseCount;           /* up to 4 */
  double noise[4][3];            /* frequency (cycles per metre), octaves, amount */
  /* Or (layerCount 0) the material's fine detail (fine 1): the texture is
   * patina_detail_noise's (RGBA: R the brush streaked along the part's x, G
   * the brush end on, B the grain, A the scratches), and the renderer draws
   * roughness *= 1 + roughness[0] * (brush - 0.5) + roughness[1] * (grain - 0.5),
   * albedo likewise, then with a = the pbr texture's R * scratch[3] and s =
   * smoothstep(1 - a, 1.15 - a, the scratches) (each scratch's value is its
   * rank: a is the share drawn): albedo = mix(albedo, albedo * scratch[0] + scratch[1], s),
   * roughness = mix(roughness, roughness * scratch[2], s), 1 at most. */
  uint32_t fine;
  double fineBrush[3];           /* frequency, octaves, stretch along x */
  double fineGrain[2];           /* frequency, octaves */
  double fineScratches[5];       /* count per tile, length least / most, width least / most (m) */
  double fineRoughness[2], fineAlbedo[2];
  double fineScratch[4];
  double fineAnisotropy;         /* the brushing's highlights drawn out across the part's x, 0..1 (KHR_materials_anisotropy's strength) */
  /* (C API 13) Over a film (PATINA_FILM): what a chip layer has of it where it is drawn, 0 to 1, and how thick, in nm;
   * and under a fine scratch, film = mix(film, film * fineScratchFilm, s). */
  double film[2], filmThickness[2];
  double fineScratchFilm;
  /* (C API 17) Over PATINA_TRANSMISSION, its R straight and G scattered, under a fine scratch: with t = fineScratchTransmission
   * and h = fineScratchHaze, G = mix(G, (G + R * h) * t, s) and then R = mix(R, R * (1 - h) * t, s). */
  double fineScratchTransmission, fineScratchHaze;
} PatinaDetailLook;
int patina_detail_look(const char* smart, const char* materialDir, PatinaDetailLook* out);

/* (C API 6) A material's placement mask as the renderer draws it over a split bake: with p the
 * placement mask (PATINA_PLACEMENT_MASK, its R) and n the intrinsic albedo's alpha * noiseMax,
 * albedo = mix(albedo, albedo target, clamp01(weight[0] * p * n)), roughness and metalness likewise
 * with weight[1] and weight[2]: drawn last, over everything. 0: none. */
typedef struct PatinaMaskLook {
  double albedo[3];              /* linear */
  double roughness, metalness;
  double weight[3];
  double noiseMax;
} PatinaMaskLook;
int patina_mask_look(const char* smart, const char* materialDir, PatinaMaskLook* out);
/* (C API 10) What a material's clear film goes with, as KHR_materials_iridescence has it: the film's index of refraction, and
 * its thickness (nm) where PATINA_FILM's G is 0 and where it is 1. The factor is 1. 0: it has none. */
typedef struct PatinaFilmLook {
  double index, least, most;
} PatinaFilmLook;
int patina_film_look(const char* smart, const char* materialDir, PatinaFilmLook* out);

/* (C API 10) Growths (frost, mould, moss...) over any material, by the smart block:
 *   "growths": [{"growth": NAME, ...its parameters, "amount": 0 to 1}]   baked in, one over the other; NAME: a sub-flow's in which something grows (moss, frost...), a
 *              .json file's in materialDir, or its definition; "amount" only to go before what the conditions make of it
 *   "conditions": {"surfaceTemperature": C, "humidity": 0 to 1, ... "spots": [{"at": [x, y, z], "radius": m, "facing": [x, y, z] (if on one side only), ...}]}
 *              (patina_subflows lists them; spots in the frame the part is baked in: the part's own for INTRINSIC and SPLIT)
 *   "growth": {"growth": NAME, ...}   bakes that growth by itself, over the material and its "growths": ALBEDO, PBR and
 *              NORMAL are then its look at its fullest, everywhere, and PATINA_GROWTH says when it reaches each texel. So its
 *              amount can change with no bake: with t = PATINA_GROWTH's R and a the amount (0 to 1),
 *                cover = smoothstep(t, t + soft, a)
 *              and albedo, roughness, metalness and normal are each mix(the part's, the growth's, cover); G * thickest is its
 *              thickness in metres, for a host that adds shape. The part itself is a bake of its own, without "growth",
 *              whose key knows nothing of it.
 * This is what the last needs; 0 if the block has no "growth". */
typedef struct PatinaGrowthLook {
  double amount;                 /* what the conditions make of it now */
  double soft, thickest;         /* metres */
} PatinaGrowthLook;
int patina_growth_look(const char* smart, const char* materialDir, PatinaGrowthLook* out);
/* A library: sub-flows and whole materials that a host's materials share, in the smart block:
 *   "library": {NAME: definition, ...}, as a material's own "library", or a .json file's name in materialDir
 * Its names are types of stages for the block's material, what that has inside, and its growths; the block's "material" can
 * be one too. A material's own go before them, and they before the built-in ones (built-in materials stay as they are). Only
 * what is used is in a part's key. */
/* The sub-flows a material can use as stages, and the conditions that growths go by, as JSON, freed with patina_free:
 * {"conditions": [{"name", "description", "default", "least", "most"}], "subflows": [{...as patina_stage_types has a stage,
 * "outputs": [names], "growth": whether something grows in it, "builtin", "material": whether it is a whole material, to go
 * over another, "definition"}]}. `material`: JSON, for its own as well, or a smart block's, for its library's too (materialDir: the working dir); NULL or "": the built-in ones, materials among them. NULL on failure, with the reason in error. */
char* patina_subflows(const char* material, char* error, uint32_t errorSize);

/* That look's tiling noise: size x size RGBA8 (the noise in RGB, mean 0.5;
 * A 255) covering tile metres, to sample linear, repeating, in each part's
 * metres (one tile per `tile`). NULL: no noise. Free with patina_free. */
uint8_t* patina_detail_noise(const PatinaDetailLook* look, uint32_t size, double tile);
void patina_free(void* p);

/* (C API 9) A material as its stages: for a host that shows or edits one (a graph in a page, components in an engine).
 * All JSON text, freed with patina_free; NULL on failure, with the reason in error. `material`: a built-in's name, a
 * .json file in materialDir, or the material's JSON itself -- which a smart block's "material" can be too -- or a smart block.
 *
 * patina_stage_types: what stages there are: [{"type", "makes" ("map", "value" or "layer"), "description",
 *   "properties": [{"name", "kind", "description", "needed", "default", "least", "most", "choices"}]}] (kinds:
 *   StageType::Property in stages.hpp).
 * patina_material_stages: the material with its "stages": [{"type", "name", ...its properties}], in order; that text is
 *   a material again.
 * patina_material_graph: {"nodes": [{"id", "stage" (its index, or -1), "type", "description", "settings", "outputs",
 *   "params"}], "edges": [{"from", "output", "to", "input"}]}. */
char* patina_stage_types(void);
char* patina_material_stages(const char* material, const char* materialDir, char* error, uint32_t errorSize);
char* patina_material_graph(const char* material, const char* materialDir, char* error, uint32_t errorSize);

/* The built-in materials. */
uint32_t patina_builtin_count(void);
const char* patina_builtin_name(uint32_t index);
/* (C API 10) The built-in library's materials by kind, as JSON: {"groups": [{"name", "materials": [names]}], "materials":
 * {name: {"ior", "scatter" (metres, for red, green and blue), "presets": {name: {"description", "params"}}}}}: a preset's
 * params go into a smart block as they are. "{}" where Patina is built without the library (CMake's PATINA_LIBRARY). */
const char* patina_catalogue(void);

#ifdef __cplusplus
}
#endif

#endif /* PATINA_H */
