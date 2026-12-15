// fusion_webgpu.js -- Fusion UI WebGPU display-list renderer.
//
// Consumes the same DL v2 (docs/dl-spec.md, kinds 0..6) as the
// Android GLES3/Vulkan shells and the desktop Vulkan shell,
// with the WGSL port in fusion_dl.wgsl beside this file. The
// vertex builder mirrors backends/common/fusion_dl_vertex.hpp
// field-for-field (32 floats/vertex, shadow quad grown by the
// blur, segmented draws split only where the kind-5 image seed
// changes); tests/webgpu checks both against one expectation.
//
// Shaped text (kind 6): the browser text stack shapes and
// rasterises each cluster (Canvas2D fillText -- HarfBuzz in
// Chromium, the platform shaper elsewhere) into one packed
// premultiplied RGBA atlas bound once per frame, the same
// contract as Android Paint. Monochrome clusters rasterise
// white and the shader tints them; colour emoji keep their
// RGB. HarfBuzz is NOT embedded in the engine; on the web the
// browser is the platform shell, exactly as Android Paint is.
//
// Every failure is loud: no adapter, shader compile error,
// DL version/kind mismatch and atlas overflow throw a named
// FusionWebGpuError so the page can fall back to the software
// rasteriser instead of showing a silent black canvas.

export const DL_VERSION = 2;
export const KIND = {
  RECT: 0, GRADIENT: 1, GLYPH: 2, FADE: 3,
  SHADOW: 4, IMAGE: 5, TEXT: 6,
};
export const NO_IMAGE_SEED = -4;
export const VERTEX_FLOATS = 32;

export class FusionWebGpuError extends Error {
  constructor(message) {
    super(message);
    this.name = 'FusionWebGpuError';
  }
}

function unpackColor(packed, alpha, out, at) {
  out[at] = ((packed >>> 24) & 255) / 255;
  out[at + 1] = ((packed >>> 16) & 255) / 255;
  out[at + 2] = ((packed >>> 8) & 255) / 255;
  out[at + 3] = ((packed & 255) / 255) * (alpha / 255);
}

// Parse the text DL interchange the web shell entry writes
// (examples/web/web_main.xp0 web_render_dl):
//   FUSION_DL <version> <logical_w> <logical_h> <count>
//   kind x y w h radius color color2 alpha seed
//   clip_x clip_y clip_w clip_h
//   ma mb mc md mtx mty        (micro-units, value * 1e6)
//   text_hex_or_-              (kind 6 cluster UTF-8, hex)
// Colors are packed RGBA unsigned. Throws on any malformed
// line -- a truncated DL must never render half a frame.
export function parseDl(text) {
  const lines = text.split('\n').filter((l) => l.trim() !== '');
  if (lines.length === 0) throw new FusionWebGpuError('empty DL');
  const head = lines[0].trim().split(/\s+/);
  if (head[0] !== 'FUSION_DL' || head.length !== 5) {
    throw new FusionWebGpuError('bad DL header: ' + lines[0]);
  }
  const version = Number(head[1]);
  const w = Number(head[2]);
  const h = Number(head[3]);
  const count = Number(head[4]);
  if (![version, w, h, count].every(Number.isFinite)) {
    throw new FusionWebGpuError('bad DL header numbers: ' + lines[0]);
  }
  if (lines.length - 1 !== count) {
    throw new FusionWebGpuError(
      `DL count mismatch: header ${count}, lines ${lines.length - 1}`);
  }
  const commands = [];
  for (let i = 0; i < count; i++) {
    const f = lines[i + 1].trim().split(/\s+/);
    if (f.length !== 21) {
      throw new FusionWebGpuError(
        `DL line ${i + 1}: want 21 fields, got ${f.length}`);
    }
    const n = f.slice(0, 20).map(Number);
    if (!n.every(Number.isFinite)) {
      throw new FusionWebGpuError(`DL line ${i + 1}: non-numeric field`);
    }
    let cluster = '';
    if (f[20] !== '-') {
      if (!/^[0-9a-fA-F]*$/.test(f[20]) || f[20].length % 2 !== 0) {
        throw new FusionWebGpuError(`DL line ${i + 1}: bad text hex`);
      }
      const bytes = new Uint8Array(f[20].length / 2);
      for (let b = 0; b < bytes.length; b++) {
        bytes[b] = parseInt(f[20].substr(b * 2, 2), 16);
      }
      cluster = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
    }
    commands.push({
      kind: n[0], x: n[1], y: n[2], w: n[3], h: n[4],
      radius: n[5], color: n[6] >>> 0, color2: n[7] >>> 0,
      alpha: n[8], seed: n[9],
      clip: [n[10], n[11], n[12], n[13]],
      m: [n[14] / 1e6, n[15] / 1e6, n[16] / 1e6,
          n[17] / 1e6, n[18] / 1e6, n[19] / 1e6],
      text: cluster,
      uv: [0, 0, 0, 0],
    });
  }
  return { version, w, h, commands };
}

// DL commands -> 32-float vertices + per-command image seed.
// uvFor(command, index) may return the kind-6 atlas UV rect.
// Throws on version/kind mismatch (never guess, never drop).
export function buildVertices(version, commands, uvFor) {
  if (version !== DL_VERSION) {
    throw new FusionWebGpuError(
      `unsupported DL version ${version} (this shell implements ${DL_VERSION})`);
  }
  const verts = new Float32Array(commands.length * 6 * VERTEX_FLOATS);
  const imageSeeds = new Array(commands.length);
  commands.forEach((c, i) => {
    if (c.kind < 0 || c.kind > 6) {
      throw new FusionWebGpuError(`unknown DL kind ${c.kind} at command ${i}`);
    }
    const base = new Float32Array(VERTEX_FLOATS);
    unpackColor(c.color, c.alpha, base, 2);
    unpackColor(c.color2, c.alpha, base, 6);
    base[10] = c.x; base[11] = c.y; base[12] = c.w; base[13] = c.h;
    base[14] = c.radius; base[15] = c.kind; base[16] = c.seed; base[17] = 0;
    base[18] = c.clip[0]; base[19] = c.clip[1];
    base[20] = c.clip[2]; base[21] = c.clip[3];
    base[22] = c.m[0]; base[23] = c.m[1]; base[24] = c.m[2];
    base[25] = c.m[3]; base[26] = c.m[4]; base[27] = c.m[5];
    const uv = (uvFor && uvFor(c, i)) || c.uv || [0, 0, 0, 0];
    base[28] = uv[0]; base[29] = uv[1]; base[30] = uv[2]; base[31] = uv[3];
    const pad = c.kind === KIND.SHADOW ? c.seed + 1 : 0;
    const qx = c.x - pad, qy = c.y - pad;
    const qw = c.w + pad * 2, qh = c.h + pad * 2;
    const px = [qx, qx + qw, qx, qx + qw, qx + qw, qx];
    const py = [qy, qy, qy + qh, qy, qy + qh, qy + qh];
    for (let k = 0; k < 6; k++) {
      const at = (i * 6 + k) * VERTEX_FLOATS;
      verts.set(base, at);
      verts[at] = px[k];
      verts[at + 1] = py[k];
    }
    imageSeeds[i] = c.kind === KIND.IMAGE ? c.seed : NO_IMAGE_SEED;
  });
  return { vertices: verts, imageSeeds };
}

// [first, end, seed] runs sharing one image seed, painter order.
export function imageSegments(imageSeeds) {
  const out = [];
  let i = 0;
  while (i < imageSeeds.length) {
    let j = i + 1;
    while (j < imageSeeds.length && imageSeeds[j] === imageSeeds[i]) j++;
    out.push([i, j, imageSeeds[i]]);
    i = j;
  }
  return out;
}

// DL_TEXT seed style (docs/dl-spec.md): seed = milli +
// style*10000, style = weight_code + family*4 + font_id*8.
export function textStyle(seed) {
  const milli = seed % 10000;
  const style = Math.floor(seed / 10000);
  const weightCode = style % 4;
  const family = Math.floor(style / 4) % 2;
  const fontId = Math.floor(style / 8);
  return {
    milli,
    weight: [400, 500, 600, 700][weightCode],
    family,
    fontId,
  };
}

const TEXT_ATLAS_W = 2048;
const TEXT_ATLAS_H = 1024;

export class FusionWebGpu {
  constructor(device, wgslText) {
    this.device = device;
    this.wgslText = wgslText;
    this.pipelines = new Map(); // format -> pipeline
    this.bindGroupLayout = null;
    this.sampler = null;
    this.uniformBuffer = null;
    this.vertexBuffer = null;
    this.vertexCapacity = 0;
    this.atlasTexture = null;   // SDF glyph atlas (r8 -> rgba8)
    this.imageTextures = new Map(); // seed -> texture
    this.dummyTexture = null;
    this.textTexture = null;    // packed shaped-cluster atlas
    this.textCache = new Map(); // key -> {x,y,w,h,pad,scale}
    this.textShelf = { x: 0, y: 0, rowH: 0 };
    this.stats = { frames: 0, commands: 0, textRasterised: 0,
                   textCacheHits: 0, atlasEvictions: 0 };
    device.addEventListener('uncapturederror', (e) => {
      console.error('Fusion WebGPU uncaptured error:', e.error.message);
      this.lastError = e.error.message;
    });
  }

  // Throws FusionWebGpuError with a named reason when WebGPU
  // is unavailable; the caller falls back loudly.
  static async create(wgslText) {
    if (typeof navigator === 'undefined' || !navigator.gpu) {
      throw new FusionWebGpuError('navigator.gpu unavailable (no WebGPU)');
    }
    const adapter = await navigator.gpu.requestAdapter();
    if (!adapter) {
      throw new FusionWebGpuError('WebGPU adapter request returned null');
    }
    const device = await adapter.requestDevice();
    const renderer = new FusionWebGpu(device, wgslText);
    await renderer.init();
    renderer.adapterInfo = adapter.info || null;
    return renderer;
  }

  async init() {
    const device = this.device;
    const module = device.createShaderModule({ code: this.wgslText });
    const info = await module.getCompilationInfo();
    const errors = info.messages.filter((m) => m.type === 'error');
    if (errors.length > 0) {
      throw new FusionWebGpuError(
        'WGSL compile error: ' +
        errors.map((m) => `${m.lineNum}:${m.linePos} ${m.message}`).join('; '));
    }
    this.shaderModule = module;
    this.bindGroupLayout = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.FRAGMENT,
          texture: { sampleType: 'float' } },
        { binding: 1, visibility: GPUShaderStage.FRAGMENT,
          texture: { sampleType: 'float' } },
        { binding: 2, visibility: GPUShaderStage.FRAGMENT,
          texture: { sampleType: 'float' } },
        { binding: 3, visibility: GPUShaderStage.FRAGMENT,
          sampler: { type: 'filtering' } },
        { binding: 4, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT,
          buffer: { type: 'uniform' } },
      ],
    });
    this.sampler = device.createSampler({
      magFilter: 'linear', minFilter: 'linear',
      addressModeU: 'clamp-to-edge', addressModeV: 'clamp-to-edge',
    });
    this.uniformBuffer = device.createBuffer({
      size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
    });
    this.dummyTexture = this.makeTexture(1, 1, new Uint8Array([0, 0, 0, 255]));
    this.textTexture = device.createTexture({
      size: [TEXT_ATLAS_W, TEXT_ATLAS_H],
      format: 'rgba8unorm',
      usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST |
             GPUTextureUsage.RENDER_ATTACHMENT,
    });
  }

  makeTexture(w, h, rgba) {
    const tex = this.device.createTexture({
      size: [w, h], format: 'rgba8unorm',
      usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST,
    });
    if (rgba) {
      this.device.queue.writeTexture(
        { texture: tex }, rgba, { bytesPerRow: w * 4 }, [w, h]);
    }
    return tex;
  }

  // SDF glyph atlas: one distance byte per texel (640x1152),
  // expanded to RGBA so one texture type serves all bindings;
  // the shader reads .r exactly like the GLES R8 atlas.
  setAtlas(bytes, w, h) {
    if (bytes.length !== w * h) {
      throw new FusionWebGpuError(
        `atlas size mismatch: ${bytes.length} bytes for ${w}x${h}`);
    }
    const rgba = new Uint8Array(w * h * 4);
    for (let i = 0; i < w * h; i++) {
      rgba[i * 4] = bytes[i];
      rgba[i * 4 + 3] = 255;
    }
    if (this.atlasTexture) this.atlasTexture.destroy();
    this.atlasTexture = this.makeTexture(w, h, rgba);
  }

  // Decoded image asset for a kind-5 seed (-2 single image,
  // 1000+asset resource-cache id), premultiplied RGBA bytes.
  setImage(seed, rgba, w, h) {
    if (rgba.length !== w * h * 4) {
      throw new FusionWebGpuError(
        `image seed ${seed}: ${rgba.length} bytes for ${w}x${h}`);
    }
    const old = this.imageTextures.get(seed);
    if (old) old.destroy();
    this.imageTextures.set(seed, this.makeTexture(w, h, rgba));
  }

  pipelineFor(format) {
    let pipeline = this.pipelines.get(format);
    if (pipeline) return pipeline;
    const sizes = [2, 4, 4, 4, 4, 4, 2, 2, 2, 4];
    let offset = 0;
    const attributes = sizes.map((size, location) => {
      const attr = {
        shaderLocation: location,
        offset: offset * 4,
        format: `float32x${size}`,
      };
      offset += size;
      return attr;
    });
    pipeline = this.device.createRenderPipeline({
      layout: this.device.createPipelineLayout({
        bindGroupLayouts: [this.bindGroupLayout],
      }),
      vertex: {
        module: this.shaderModule,
        entryPoint: 'vs_main',
        buffers: [{ arrayStride: VERTEX_FLOATS * 4, attributes }],
      },
      fragment: {
        module: this.shaderModule,
        entryPoint: 'fs_main',
        targets: [{
          format,
          blend: {
            color: { srcFactor: 'src-alpha',
                     dstFactor: 'one-minus-src-alpha', operation: 'add' },
            alpha: { srcFactor: 'one',
                     dstFactor: 'one-minus-src-alpha', operation: 'add' },
          },
        }],
      },
      primitive: { topology: 'triangle-list' },
    });
    this.pipelines.set(format, pipeline);
    return pipeline;
  }

  // Rasterise one shaped cluster into the packed atlas (or
  // reuse the cached entry) and return its UV rect for the
  // command quad. The bitmap is the advance box at `scale`
  // plus pad; the pen sits at pad and the baseline 13/16 em
  // below the line top, mirroring the Android shell mapping.
  textUv(command, scale) {
    const style = textStyle(command.seed);
    const key = [command.text, command.seed, command.w, command.h,
                 Math.round(scale * 100)].join('|');
    let entry = this.textCache.get(key);
    if (entry) {
      this.stats.textCacheHits++;
    } else {
      entry = this.rasteriseCluster(command, style, scale);
      this.textCache.set(key, entry);
    }
    const bx0 = entry.pad;
    const bx1 = entry.pad + command.w * scale;
    const by0 = entry.pad;
    const by1 = entry.pad + command.h * scale;
    return [
      (entry.x + bx0) / TEXT_ATLAS_W,
      (entry.y + by0) / TEXT_ATLAS_H,
      (entry.x + bx1) / TEXT_ATLAS_W,
      (entry.y + by1) / TEXT_ATLAS_H,
    ];
  }

  rasteriseCluster(command, style, scale) {
    const pad = Math.ceil(4 * scale);
    const w = Math.ceil(command.w * scale) + pad * 2;
    const h = Math.ceil(command.h * scale) + pad * 2;
    if (w > TEXT_ATLAS_W || h > TEXT_ATLAS_H) {
      throw new FusionWebGpuError(
        `shaped cluster ${w}x${h} exceeds text atlas ` +
        `${TEXT_ATLAS_W}x${TEXT_ATLAS_H}`);
    }
    let spot = this.atlasAlloc(w, h);
    if (!spot) {
      // Evict-all retry once (entries are re-rasterisable);
      // a second failure is a loud error, never a dropped glyph.
      this.textCache.clear();
      this.textShelf = { x: 0, y: 0, rowH: 0 };
      this.stats.atlasEvictions++;
      spot = this.atlasAlloc(w, h);
      if (!spot) throw new FusionWebGpuError('shaped-text atlas full');
    }
    const canvas = typeof OffscreenCanvas !== 'undefined'
      ? new OffscreenCanvas(w, h)
      : Object.assign(document.createElement('canvas'), { width: w, height: h });
    const ctx = canvas.getContext('2d');
    const px = 16 * (style.milli / 1000) * scale;
    const family = style.family === 1
      ? 'ui-monospace, monospace'
      : 'system-ui, sans-serif';
    ctx.font = `${style.weight} ${px}px ${family}`;
    ctx.fillStyle = '#ffffff';
    ctx.textBaseline = 'alphabetic';
    // Baseline 13/16 em below the line top (engine line box).
    ctx.fillText(command.text, pad, pad + 13 * (style.milli / 1000) * scale);
    this.device.queue.copyExternalImageToTexture(
      { source: canvas },
      { texture: this.textTexture, origin: [spot.x, spot.y],
        premultipliedAlpha: true },
      [w, h]);
    this.stats.textRasterised++;
    return { x: spot.x, y: spot.y, w, h, pad };
  }

  atlasAlloc(w, h) {
    const shelf = this.textShelf;
    if (shelf.x + w > TEXT_ATLAS_W) {
      shelf.x = 0;
      shelf.y += shelf.rowH;
      shelf.rowH = 0;
    }
    if (shelf.y + h > TEXT_ATLAS_H) return null;
    const spot = { x: shelf.x, y: shelf.y };
    shelf.x += w;
    shelf.rowH = Math.max(shelf.rowH, h);
    return spot;
  }

  bindGroupFor(imageSeed) {
    const image = this.imageTextures.get(imageSeed) || this.dummyTexture;
    return this.device.createBindGroup({
      layout: this.bindGroupLayout,
      entries: [
        { binding: 0, resource: (this.atlasTexture || this.dummyTexture).createView() },
        { binding: 1, resource: image.createView() },
        { binding: 2, resource: this.textTexture.createView() },
        { binding: 3, resource: this.sampler },
        { binding: 4, resource: { buffer: this.uniformBuffer } },
      ],
    });
  }

  // Shared draw: target view + format + device-pixel size.
  // scale maps logical px to device px; offsetY is the
  // logical-px pan (IME/keyboard), as in the native shells.
  draw(targetView, format, dl, opts) {
    const { width, height, scale = 1, offsetY = 0,
            clear = [0.05, 0.05, 0.10, 1] } = opts;
    const { vertices, imageSeeds } = buildVertices(
      dl.version, dl.commands,
      (c) => (c.kind === KIND.TEXT ? this.textUv(c, scale) : null));
    const device = this.device;
    const bytes = vertices.byteLength;
    if (!this.vertexBuffer || this.vertexCapacity < bytes) {
      if (this.vertexBuffer) this.vertexBuffer.destroy();
      this.vertexCapacity = Math.max(bytes, 65536);
      this.vertexBuffer = device.createBuffer({
        size: this.vertexCapacity,
        usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST,
      });
    }
    device.queue.writeBuffer(this.vertexBuffer, 0, vertices);
    const uniform = new Float32Array(8);
    uniform[0] = width; uniform[1] = height;
    uniform[2] = scale; uniform[3] = offsetY;
    uniform[4] = dl.h; uniform[5] = 0;
    device.queue.writeBuffer(this.uniformBuffer, 0, uniform);
    const encoder = device.createCommandEncoder();
    const pass = encoder.beginRenderPass({
      colorAttachments: [{
        view: targetView,
        clearValue: { r: clear[0], g: clear[1], b: clear[2], a: clear[3] },
        loadOp: 'clear', storeOp: 'store',
      }],
    });
    pass.setPipeline(this.pipelineFor(format));
    pass.setVertexBuffer(0, this.vertexBuffer);
    let boundSeed = null;
    for (const [first, end, seed] of imageSegments(imageSeeds)) {
      if (seed !== NO_IMAGE_SEED && seed !== boundSeed) {
        pass.setBindGroup(0, this.bindGroupFor(seed));
        boundSeed = seed;
      } else if (boundSeed === null) {
        pass.setBindGroup(0, this.bindGroupFor(NO_IMAGE_SEED));
        boundSeed = NO_IMAGE_SEED;
      }
      pass.draw((end - first) * 6, 1, first * 6);
    }
    pass.end();
    device.queue.submit([encoder.finish()]);
    this.stats.frames++;
    this.stats.commands = dl.commands.length;
  }

  // Present to a canvas. The canvas backing store is sized by
  // the caller (logical * devicePixelRatio); scale is derived.
  renderToCanvas(canvas, dl, opts = {}) {
    if (!this.context || this.contextCanvas !== canvas) {
      this.context = canvas.getContext('webgpu');
      if (!this.context) {
        throw new FusionWebGpuError('canvas webgpu context unavailable');
      }
      this.canvasFormat = navigator.gpu.getPreferredCanvasFormat();
      this.context.configure({
        device: this.device, format: this.canvasFormat,
        alphaMode: 'opaque',
      });
      this.contextCanvas = canvas;
    }
    const scale = opts.scale ?? (canvas.width / dl.w);
    this.draw(this.context.getCurrentTexture().createView(),
              this.canvasFormat, dl,
              { width: canvas.width, height: canvas.height,
                scale, offsetY: opts.offsetY ?? 0, clear: opts.clear });
  }

  // Offscreen render + RGBA readback (headless proof path;
  // same pipeline/vertices as the canvas path, rgba8unorm).
  async renderOffscreen(dl, width, height, opts = {}) {
    const device = this.device;
    const scale = opts.scale ?? (width / dl.w);
    const target = device.createTexture({
      size: [width, height], format: 'rgba8unorm',
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC,
    });
    this.draw(target.createView(), 'rgba8unorm', dl,
              { width, height, scale, offsetY: opts.offsetY ?? 0,
                clear: opts.clear });
    const bytesPerRow = Math.ceil(width * 4 / 256) * 256;
    const staging = device.createBuffer({
      size: bytesPerRow * height,
      usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ,
    });
    const encoder = device.createCommandEncoder();
    encoder.copyTextureToBuffer(
      { texture: target }, { buffer: staging, bytesPerRow },
      [width, height]);
    device.queue.submit([encoder.finish()]);
    await staging.mapAsync(GPUMapMode.READ);
    const mapped = new Uint8Array(staging.getMappedRange());
    const rgba = new Uint8Array(width * height * 4);
    for (let y = 0; y < height; y++) {
      rgba.set(mapped.subarray(y * bytesPerRow, y * bytesPerRow + width * 4),
               y * width * 4);
    }
    staging.unmap();
    staging.destroy();
    target.destroy();
    return rgba;
  }
}
