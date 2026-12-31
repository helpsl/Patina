// The WebAssembly package, in Node (no WebGL2 there: the processor bakes).
//   node test_wasm.mjs PACKAGE [OUT]     OUT: a file for the images' bytes, to hold against another build's
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const folder = resolve(process.argv[2]);
const { Patina, PatinaClient, CancelledError, WorkerFunctions } = await import(pathToFileURL(join(folder, 'Patina.mjs')).href);
const patina = await Patina.load(readFileSync(join(folder, 'patina.wasm')));

/** The block of baked_part.hpp, with a smaller one on it. */
export function Part() {
  const mesh = { positions: [], normals: [], uvs: [], indices: [], faces: [] };
  const box = (lo, hi) => {
    for (let axis = 0; axis < 3; ++axis)
      for (let sign = 0; sign < 2; ++sign) {
        const u = (axis + 1) % 3, v = (axis + 2) % 3, base = mesh.positions.length / 3;
        for (let k = 0; k < 4; ++k) {
          const p = [0, 0, 0], n = [0, 0, 0];
          p[axis] = sign ? hi[axis] : lo[axis];
          p[u] = k === 1 || k === 2 ? hi[u] : lo[u];
          p[v] = k >= 2 ? hi[v] : lo[v];
          n[axis] = sign ? 1 : -1;
          mesh.positions.push(...p), mesh.normals.push(...n);
          mesh.uvs.push(Math.fround(Math.fround(p[u]) - Math.fround(lo[u])), Math.fround(Math.fround(p[v]) - Math.fround(lo[v])));
        }
        mesh.faces.push(mesh.indices.length, 6);
        mesh.indices.push(...(sign ? [0, 1, 2, 0, 2, 3] : [0, 2, 1, 0, 3, 2]).map((i) => base + i));
      }
  };
  box([0, 0, 0], [0.2, 0.12, 0.06]);
  box([0.05, 0.03, 0.06], [0.11, 0.08, 0.1]);
  return mesh;
}
const contacts = [{ centre: [0.15, 0.1, 0.05], radius: 0.05, strength: 0.9 }];
const mesh = Part(), bytes = [];

assert(patina.builtins().includes('worn_paint'));
assert.equal(patina.stageTypes().length, 11);
for (const material of patina.builtins()) {
  const stages = patina.materialStages(material);
  assert.deepEqual(patina.materialStages(stages), stages);
  const graph = patina.materialGraph(stages);
  assert.equal(graph.nodes.length, stages.stages.length + 2);
  const smart = { texel: 0.002, normals: true };
  const named = patina.bake(mesh, { ...smart, material }, { name: 'gpu_test', contacts });
  const chained = patina.bake(mesh, { ...smart, material: stages }, { name: 'gpu_test', contacts });
  assert.deepEqual(named, chained);
  assert.equal(named.webgl2, false);
  assert.equal(named.uvs.length, 2 * (mesh.positions.length / 3 + named.copiedFrom.length));
  for (const image of ['albedo', 'pbr', 'normal', 'masks'])
    if (named.images[image])
      bytes.push(Buffer.from(named.images[image].rgba));
}
// Films and growths.
const { groups, growths } = patina.catalogue();
assert.deepEqual(groups.flatMap((g) => g.materials).sort(), patina.builtins().sort());
const { conditions, subflows } = patina.subflows();
assert.deepEqual(subflows.filter((f) => f.growth).map((f) => f.type).sort(), Object.keys(growths).sort());
assert(conditions.length >= 8 && subflows.some((f) => f.type === 'chipped_paint' && f.makes === 'layer' && f.outputs.length === 2));
const own = { name: 'own', library: { half: { inputs: { x: 1 }, stages: [], outputs: { half: '0.5 * x' } } }, stages: [{ type: 'half', name: 'a', x: 'convex' }, { type: 'layer', roughness: 'a' }] };
assert.equal(patina.subflows(own).subflows[0].type, 'half');
const shared = { half: own.library.half, plain: { params: { grey: 0.3 }, stages: [{ type: 'half', name: 'a', x: '$grey' }, { type: 'layer', roughness: 'a' }] } };
assert.deepEqual(patina.subflows({ library: shared }).subflows.slice(0, 2).map((f) => [f.type, f.material]), [['half', false], ['plain', true]]);
assert.equal(patina.materialStages({ material: 'plain', library: shared }).library.half.stages.length, 0);
assert.deepEqual(subflows.filter((f) => f.material).map((f) => f.type).sort(), patina.builtins().sort());
assert(patina.bake(mesh, { material: own, texel: 0.004 }).images.pbr);
assert(patina.bake(mesh, { material: 'titanium_heat', texel: 0.004 }).images.film);
assert(patina.bake(mesh, { material: 'used_glass', texel: 0.004, transmission: true }).images.transmission.rgba[0] > 100);
assert(!patina.bake(mesh, { material: 'used_glass', texel: 0.004 }).images.transmission);
{
  const { images, height } = patina.bakeRepeating({ material: 'rock', normals: true, height: true }, { metres: 0.4, pixels: 64, facing: 'x' });
  assert(images.albedo.width === 64 && images.normal.height === 64 && height.values.length === 64 * 64 && !images.variantAlbedo);
  let why = '';
  try { patina.bakeRepeating({ material: 'wood' }, { pixels: 64 }); } catch (e) { why = e.message; }
  assert(why.includes("can't repeat"));
}
{
  const { height, images } = patina.bake(mesh, { material: 'worn_paint', texel: 0.004, normals: true, height: true });
  assert(height && height.values.length === height.width * height.height && height.width === images.albedo.width);
  assert(height.least < height.most && Math.max(...height.values) === 65535 && Math.min(...height.values) === 0);
  assert(!patina.bake(mesh, { material: 'worn_paint', texel: 0.004 }).height);
}
{
  const material = { name: 'sign', images: { sign: {} }, stages: [{ type: 'layer', albedo: 'image(sign, 0, 0, 1)', roughness: 'imageCover(sign, 0, 0, 1)', metalness: 0 }] };
  const red = { width: 2, height: 2, rgba: Uint8Array.from([255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255]) };
  const first = ({ albedo, pbr }) => [...albedo.rgba.subarray(0, 3), pbr.rgba[1]];
  assert.deepEqual(first(patina.bake(mesh, { material, texel: 0.004 }, { images: { sign: red, other: red } }).images), [255, 0, 0, 255]);
  assert.deepEqual(first(patina.bake(mesh, { material, texel: 0.004 }).images), [0, 0, 0, 0]);
  assert.throws(() => patina.bake(mesh, { material }, { images: { sign: { ...red, width: 3 } } }), /sign/);
}
assert.equal(patina.filmLook({ material: 'titanium_heat', thickest: 90 }).most, 90);
assert.equal(patina.filmLook({ material: 'worn_paint' }), null);
for (const [growth, { sample }] of Object.entries(growths)) {
  const smart = { material: 'worn_paint', texel: 0.004, growth, conditions: sample };
  assert(patina.growthLook(smart).amount > 0);
  const { images } = patina.bake(mesh, smart, { name: 'gpu_test', contacts });
  assert(images.growth && !images.film);
  bytes.push(Buffer.from(images.albedo.rgba), Buffer.from(images.growth.rgba));
}
// What it won't take comes back as an error, and it goes on after one.
assert.throws(() => patina.materialStages({ stages: [{ type: 'blur', name: 'soft', source: 'nothing + ' }] }), /soft|blur|generators/);
assert.throws(() => patina.materialStages('no such material'), /no such material/);
assert.throws(() => patina.bake({ ...mesh, indices: [0, 1, 99] }, {}), /vertices|face/);
assert.throws(() => patina.bake(mesh, { gloss: 1 }), /gloss/);
const size = patina.buffer.byteLength;
for (let i = 0; i < 20; ++i)
  patina.bake(mesh, { texel: 0.004 }, { contacts, mode: 'split' });
assert(patina.buffer.byteLength <= 1.5 * size, 'memory that is not given back');
await TestWorker();
if (process.argv[3])
  writeFileSync(process.argv[3], Buffer.concat(bytes));
console.log(`All package checks passed (${size >> 20} MB used)`);

/** The worker's script in this thread: what it hears and says goes through a channel, copied and handed over as a worker's is. */
async function TestWorker() {
  const { port1: inside, port2: outside } = new MessageChannel();
  const script = pathToFileURL(join(folder, 'PatinaWorker.mjs')).href;
  globalThis.self = Object.assign(inside, { location: { href: script } });
  globalThis.fetch = async (url) => readFileSync(fileURLToPath(url));   // (Node's own takes no file's URL)
  const client = new PatinaClient(Object.assign(outside, { terminate: () => outside.close() }));
  const smart = { material: 'worn_paint', texel: 0.004, height: true };
  const early = client.bake(mesh, smart, { contacts });
  await import(script);

  const { used, reason } = await client.ready;
  assert(!used && reason);
  assert.deepEqual(await early, patina.bake(mesh, smart, { contacts }));
  assert.deepEqual(await client.bakeRepeating({ material: 'rock' }, { pixels: 64 }), patina.bakeRepeating({ material: 'rock' }, { pixels: 64 }));
  const given = { filmLook: [{ material: 'titanium_heat' }], growthLook: [{}], materialStages: ['rock'], materialGraph: ['rock'] };
  for (const name of WorkerFunctions.filter((f) => !f.startsWith('bake')))
    assert.deepEqual(await client[name](...given[name] ?? []), patina[name](...given[name] ?? []), name);
  await assert.rejects(client.materialStages('no such material'), /no such material/);
  await assert.rejects(client.bake(mesh, { material: () => 0 }), { name: 'DataCloneError' });

  const first = client.bake(mesh, smart), dropped = client.bake(mesh, smart), last = client.builtins();
  client.cancel(dropped);
  await assert.rejects(dropped, CancelledError);
  assert((await first).images.albedo && (await last).length);
  const unanswered = client.bake(mesh, smart);
  client.terminate();
  await assert.rejects(unanswered, CancelledError);
}
