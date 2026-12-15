// Node unit checks for the WebGPU DL renderer (no GPU needed):
// DL text parsing, vertex building against the same
// expectations as tests/desktop/test_dl_vertex.cpp (the C++
// builder), image segmentation, text-style decoding, loud
// errors, and WGSL contract checks. The GPU proof itself is
// headless.html via run_headless.py.
import assert from 'node:assert';
import { readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  parseDl, buildVertices, imageSegments, textStyle,
  FusionWebGpuError, DL_VERSION,
} from '../../backends/webgpu/fusion_webgpu.js';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
let n = 0;
const ok = (name, cond) => {
  assert(cond, name);
  n++;
  console.log('ok   ' + name);
};

// parseDl: header, fields, micro-units, hex cluster text.
const clusterHex = Buffer.from('ক্ষ', 'utf8').toString('hex');
const dl = parseDl(
  'FUSION_DL 2 420 760 2\n' +
  '0 0 0 420 760 0 303177471 303177471 255 0 0 0 420 760 ' +
  '1000000 0 0 1000000 0 0 -\n' +
  `6 10 20 30 16 0 4294967295 4294967295 200 1000 0 0 420 760 ` +
  `500000 0 0 500000 1500000 -250000 ${clusterHex}\n`);
ok('parse header', dl.version === 2 && dl.w === 420 && dl.h === 760);
ok('parse rect', dl.commands[0].kind === 0 &&
   dl.commands[0].color === 303177471);
ok('parse text cluster', dl.commands[1].text === 'ক্ষ' &&
   dl.commands[1].m[0] === 0.5 && dl.commands[1].m[4] === 1.5 &&
   dl.commands[1].m[5] === -0.25);
assert.throws(() => parseDl('FUSION_DL 2 1 1 2\n0 0 0 1 1 0 0 0 255 0 0 0 1 1 1000000 0 0 1000000 0 0 -\n'),
              FusionWebGpuError);
ok('parse count mismatch throws', true);
assert.throws(() => parseDl('nope\n'), FusionWebGpuError);
ok('parse bad header throws', true);

// buildVertices: shared expectation with the C++ builder test.
const commands = [
  { kind: 0, x: 8, y: 8, w: 32, h: 32, radius: 4,
    color: 0xff0000ff, color2: 0x0000ffff, alpha: 255, seed: 0,
    clip: [0, 0, 128, 128], m: [1, 0, 0, 1, 0, 0], uv: [0, 0, 0, 0] },
  { kind: 4, x: 88, y: 56, w: 32, h: 32, radius: 6,
    color: 0x000000ff, color2: 0x000000ff, alpha: 204, seed: 8,
    clip: [0, 0, 128, 128], m: [1, 0, 0, 1, 0, 0], uv: [0, 0, 0, 0] },
  { kind: 5, x: 8, y: 56, w: 32, h: 32, radius: 0,
    color: 0xffffffff, color2: 0xffffffff, alpha: 255, seed: -2,
    clip: [0, 0, 128, 128], m: [1, 0, 0, 1, 0, 0], uv: [0, 0, 0, 0] },
];
const { vertices, imageSeeds } = buildVertices(DL_VERSION, commands);
ok('vertex count', vertices.length === 3 * 6 * 32);
ok('rect first vertex pos', vertices[0] === 8 && vertices[1] === 8);
ok('rect colour unpack', vertices[2] === 1 && vertices[3] === 0 &&
   vertices[5] === 1);
ok('rect misc', vertices[14] === 4 && vertices[15] === 0 &&
   vertices[16] === 0);
ok('shadow quad grown by blur+1',
   vertices[6 * 32] === 88 - 9 && vertices[6 * 32 + 1] === 56 - 9);
ok('shadow alpha', Math.abs(vertices[6 * 32 + 5] - 0.8) < 1e-6);
ok('image seeds', JSON.stringify(imageSeeds) === '[-4,-4,-2]');
ok('segments', JSON.stringify(imageSegments(imageSeeds)) ===
   '[[0,2,-4],[2,3,-2]]');
assert.throws(() => buildVertices(1, commands), /unsupported DL version 1/);
ok('version mismatch throws', true);
assert.throws(
  () => buildVertices(2, [{ ...commands[0], kind: 9 }]),
  /unknown DL kind 9/);
ok('unknown kind throws', true);

// textStyle seed packing (docs/dl-spec.md).
const st = textStyle(1000 + (2 + 1 * 4 + 3 * 8) * 10000);
ok('text style', st.milli === 1000 && st.weight === 600 &&
   st.family === 1 && st.fontId === 3);

// WGSL contract: entry points, bindings, every kind branch.
const wgsl = readFileSync(join(root, 'backends/webgpu/fusion_dl.wgsl'),
                          'utf8');
for (const needle of ['fn vs_main', 'fn fs_main', '@binding(0)',
                      '@binding(4)', 'textureSample(u_atlas',
                      'textureSample(u_image', 'textureSample(u_text',
                      'kind > 1.5', 'kind > 2.5', 'kind > 3.5',
                      'kind > 5.5', 'kind > 4.5', 'kind > 0.5',
                      'fwidth(glyph_dist)', 'smoothstep(0.06, 0.18, sat)']) {
  ok('wgsl has ' + needle, wgsl.includes(needle));
}

// The examples/web copies must not drift from the canonical
// backend files (build.sh copies them; this diff-checks).
for (const f of ['fusion_webgpu.js', 'fusion_dl.wgsl']) {
  ok('web copy in sync ' + f,
     readFileSync(join(root, 'backends/webgpu', f), 'utf8') ===
     readFileSync(join(root, 'examples/web', f), 'utf8'));
}

console.log(`WEBGPU UNIT OK ${n} checks`);
