// wasi_shim.js -- minimal WASI preview1 host for the Fusion web
// demo. Implements exactly the imports the module uses (args,
// fd_*, path_open, proc_exit) over an in-memory filesystem with
// one preopened directory "." — enough for the engine to write
// frame.png and for stdout to reach the console. Not a general
// WASI implementation: unknown paths/fds report honest errno
// codes instead of pretending.
'use strict';

class ProcExit extends Error {
  constructor(code) { super('proc_exit ' + code); this.code = code; }
}

function makeWasiShim(log) {
  const files = new Map(); // path -> Uint8Array
  const fds = new Map();   // fd -> {path, pos, append}
  let nextFd = 4;          // 0,1,2 stdio; 3 = preopen "."
  let memory = null;
  const mem = () => new DataView(memory.buffer);
  const bytes = () => new Uint8Array(memory.buffer);
  const ERR = { BADF: 8, INVAL: 28, IO: 29, ISDIR: 31, NOENT: 44, NOTDIR: 54, NOTSUP: 58 };

  function writeIovs(fd, iovs, iovsLen, nwrittenPtr) {
    let total = 0;
    const chunks = [];
    for (let i = 0; i < iovsLen; i++) {
      const ptr = mem().getUint32(iovs + i * 8, true);
      const len = mem().getUint32(iovs + i * 8 + 4, true);
      chunks.push(bytes().slice(ptr, ptr + len));
      total += len;
    }
    if (fd === 1 || fd === 2) {
      const text = new TextDecoder().decode(
        chunks.reduce((a, c) => { const b = new Uint8Array(a.length + c.length); b.set(a); b.set(c, a.length); return b; }, new Uint8Array()));
      if (text) log(text.replace(/\n$/, ''));
    } else {
      const entry = fds.get(fd);
      if (!entry) return ERR.BADF;
      let data = files.get(entry.path) || new Uint8Array();
      for (const chunk of chunks) {
        const end = entry.pos + chunk.length;
        if (end > data.length) {
          const grown = new Uint8Array(end);
          grown.set(data);
          data = grown;
        }
        data.set(chunk, entry.pos);
        entry.pos = end;
      }
      files.set(entry.path, data);
    }
    mem().setUint32(nwrittenPtr, total, true);
    return 0;
  }

  const imports = {
    args_sizes_get(argcPtr, argvBufSizePtr) {
      mem().setUint32(argcPtr, 1, true);
      mem().setUint32(argvBufSizePtr, 12, true); // "fusion_web\0"
      return 0;
    },
    args_get(argvPtr, argvBufPtr) {
      mem().setUint32(argvPtr, argvBufPtr, true);
      bytes().set(new TextEncoder().encode('fusion_web\0'), argvBufPtr);
      return 0;
    },
    fd_close(fd) {
      if (fd >= 4) fds.delete(fd);
      return 0;
    },
    fd_fdstat_get(fd, bufPtr) {
      // fs_filetype: 2 = character device (stdio), 3 = directory
      // (preopen), 4 = regular file. Flags/rights zeroed: wasi-libc
      // only needs the type + append flag for our paths.
      bytes().fill(0, bufPtr, bufPtr + 24);
      const type = fd === 3 ? 3 : (fd < 3 ? 2 : 4);
      mem().setUint8(bufPtr, type);
      const entry = fds.get(fd);
      if (entry && entry.append) mem().setUint16(bufPtr + 2, 1, true); // FDFLAGS_APPEND
      return 0;
    },
    fd_fdstat_set_flags() { return 0; },
    fd_prestat_get(fd, bufPtr) {
      if (fd !== 3) return ERR.BADF;
      mem().setUint8(bufPtr, 0);               // prestat type: dir
      mem().setUint32(bufPtr + 4, 1, true);    // path len: "."
      return 0;
    },
    fd_prestat_dir_name(fd, pathPtr, pathLen) {
      if (fd !== 3) return ERR.BADF;
      bytes().set(new TextEncoder().encode('.').subarray(0, pathLen), pathPtr);
      return 0;
    },
    fd_read(fd, iovs, iovsLen, nreadPtr) {
      if (fd === 0) { mem().setUint32(nreadPtr, 0, true); return 0; } // stdin EOF
      const entry = fds.get(fd);
      if (!entry) return ERR.BADF;
      const data = files.get(entry.path) || new Uint8Array();
      let total = 0;
      for (let i = 0; i < iovsLen; i++) {
        const ptr = mem().getUint32(iovs + i * 8, true);
        const len = mem().getUint32(iovs + i * 8 + 4, true);
        const chunk = data.subarray(entry.pos, entry.pos + len);
        bytes().set(chunk, ptr);
        entry.pos += chunk.length;
        total += chunk.length;
        if (chunk.length < len) break;
      }
      mem().setUint32(nreadPtr, total, true);
      return 0;
    },
    fd_seek(fd, offset, whence, newPosPtr) {
      const entry = fds.get(fd);
      if (!entry) return ERR.BADF;
      const size = (files.get(entry.path) || new Uint8Array()).length;
      const off = Number(offset);
      entry.pos = whence === 0 ? off : whence === 1 ? entry.pos + off : size + off;
      if (entry.pos < 0) entry.pos = 0;
      mem().setBigUint64(newPosPtr, BigInt(entry.pos), true);
      return 0;
    },
    fd_write: writeIovs,
    path_open(dirFd, dirFlags, pathPtr, pathLen, oflags, fsRightsBase,
              fsRightsInheriting, fdFlags, openedFdPtr) {
      if (dirFd !== 3) return ERR.BADF;
      const path = new TextDecoder().decode(bytes().subarray(pathPtr, pathPtr + pathLen));
      const create = (oflags & 1) !== 0;    // OFLAGS_CREAT
      const trunc = (oflags & 8) !== 0;     // OFLAGS_TRUNC
      const append = (fdFlags & 1) !== 0;   // FDFLAGS_APPEND
      if (!files.has(path)) {
        if (!create) return ERR.NOENT;
        files.set(path, new Uint8Array());
      }
      if (trunc) files.set(path, new Uint8Array());
      const fd = nextFd++;
      const size = files.get(path).length;
      fds.set(fd, { path, pos: append ? size : 0, append });
      mem().setUint32(openedFdPtr, fd, true);
      return 0;
    },
    proc_exit(code) { throw new ProcExit(code); },
  };

  return {
    imports,
    ProcExit,
    bind(instance) { memory = instance.exports.memory; },
    readFile(path) { return files.get(path) || null; },
  };
}

if (typeof module !== 'undefined') module.exports = { makeWasiShim, ProcExit };
