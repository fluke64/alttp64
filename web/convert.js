// Makes the port's cartridge from the player's own ROM of A Link to the Past (USA), in the browser or under Node.
//
//   rom    = await Converter.findRom(bytes, name)       the clean ROM out of a dropped file (.sfc, .smc or .zip)
//   assets = Converter.makeAssets(rom)                  the game data file the engine reads (zelda3_assets.dat)
//   cart   = Converter.makeCartridge(engine, assets)    the engine ROM with the game data appended (.z64)
//
// Nothing of the game is in this file: graphics, maps, text, music and tables are read from the ROM by address.
// makeAssets gives the same bytes as zelda3's asset tool (engine/assets), which extracts the ROM to pictures and text
// files and compiles those again; here the data goes straight across, and the comments name what that round trip
// changes. makeCartridge gives the same bytes as tools/make_cartridge.py.
var Converter = (function () {
  'use strict';

  // `brief` is the message in a few words, for the page.
  function fail(message, brief) {
    throw Object.assign(new Error(message), {brief});
  }

  // ---- checksums ----

  const CRC_TABLE = Uint32Array.from({length: 256}, (_, n) => {
    for (let k = 0; k < 8; k++) n = n & 1 ? n >>> 1 ^ 0xedb88320 : n >>> 1;
    return n;
  });

  function crc32(bytes) {
    let c = 0xffffffff;
    for (let i = 0; i < bytes.length; i++) c = CRC_TABLE[(c ^ bytes[i]) & 0xff] ^ c >>> 8;
    return ~c >>> 0;
  }

  // SHA-1 and SHA-256 are written out here because crypto.subtle is missing on file:// pages in some browsers.
  // Both cut the message, a 0x80 byte, zeros and the 64-bit length in bits into blocks of 16 big-endian words.
  function digest(bytes, state, addBlock) {
    const data = new Uint8Array(bytes.length + 72 & ~63), view = new DataView(data.buffer), w = new Int32Array(80);
    data.set(bytes);
    data[bytes.length] = 0x80;
    view.setUint32(data.length - 8, bytes.length / 0x20000000);
    view.setUint32(data.length - 4, bytes.length << 3);
    for (let at = 0; at < data.length; at += 64) {
      for (let i = 0; i < 16; i++) w[i] = view.getInt32(at + i * 4);
      addBlock(state, w);
    }
    const out = new Uint8Array(state.length * 4);
    state.forEach((v, i) => new DataView(out.buffer).setInt32(i * 4, v));
    return out;
  }

  const rol = (x, n) => x << n | x >>> 32 - n;
  const ror = (x, n) => x >>> n | x << 32 - n;

  function sha1(bytes) {
    const hash = digest(bytes, Int32Array.of(0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0), (h, w) => {
      for (let i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
      let [a, b, c, d, e] = h;
      for (let i = 0; i < 80; i++) {
        const f = i < 20 ? (b & c | ~b & d) + 0x5a827999 : i < 40 ? (b ^ c ^ d) + 0x6ed9eba1 :
                  i < 60 ? (b & c | b & d | c & d) + 0x8f1bbcdc : (b ^ c ^ d) + 0xca62c1d6;
        const t = rol(a, 5) + f + e + w[i] | 0;
        e = d; d = c; c = rol(b, 30); b = a; a = t;
      }
      h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    });
    return Array.from(hash, b => b.toString(16).padStart(2, '0')).join('').toUpperCase();
  }

  const SHA256_K = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
  ];

  function sha256(bytes) {
    return digest(bytes, Int32Array.of(0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                       0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19), (state, w) => {
      for (let i = 16; i < 64; i++) {
        const s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >>> 3;
        const s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >>> 10;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
      }
      let [a, b, c, d, e, f, g, h] = state;
      for (let i = 0; i < 64; i++) {
        const t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + (e & f ^ ~e & g) + SHA256_K[i] + w[i] | 0;
        const t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + (a & b ^ a & c ^ b & c) | 0;
        h = g; g = f; f = e; e = d + t1 | 0; d = c; c = b; b = a; a = t1 + t2 | 0;
      }
      [a, b, c, d, e, f, g, h].forEach((v, i) => { state[i] += v; });
    });
  }

  // ---- the player's file ----

  const GAME = 'A Link to the Past (USA)';
  const ROM_SHA1 = '6D4F10A8B10E10DBE624CB23CF03B88BB8252973';
  const ROM_SIZE = 0x100000;
  const COPIER_HEADER = 0x200;    // some copiers put this many bytes of their own before the ROM

  const isRomSize = n => n == ROM_SIZE || n == ROM_SIZE + COPIER_HEADER;
  const number = n => n.toLocaleString('en-US');
  const startsWith = (bytes, ...first) => first.every((b, i) => bytes[i] == b);

  function checkRom(bytes, what) {
    if (!isRomSize(bytes.length)) {
      fail(`${what} is not the right file: it is ${number(bytes.length)} bytes long, and a ROM of ${GAME} is ` +
           `${number(ROM_SIZE)} bytes (${number(ROM_SIZE + COPIER_HEADER)} with a copier header).`, 'Wrong Game');
    }
    const rom = Uint8Array.from(bytes.subarray(bytes.length - ROM_SIZE)), hash = sha1(rom);
    if (hash != ROM_SHA1) {
      fail(`${what} has the right size, but it is not the USA version of the game. What is needed is an unchanged ` +
           `"Legend of Zelda, The - ${GAME}" ROM: versions from other countries, translations and patched ROMs ` +
           `do not work. (Its SHA-1 is ${hash}; the USA version's is ${ROM_SHA1}.)`);
    }
    return rom;
  }

  // The files a zip lists in its central directory, or null if the zip cannot be read.
  function zipEntries(bytes) {
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
    const u16 = at => view.getUint16(at, true), u32 = at => view.getUint32(at, true);
    let end = bytes.length - 22;                    // the end record, before a comment of up to 64 KB
    while (end >= 0 && u32(end) != 0x06054b50) end--;
    if (end < 0) return null;
    const base = end - u32(end + 12) - u32(end + 16);    // offsets count from here if something precedes the zip
    const entries = [];
    try {
      let at = base + u32(end + 16);
      for (let n = u16(end + 10); n > 0; n--) {
        if (u32(at) != 0x02014b50) return null;
        const nameEnd = at + 46 + u16(at + 28), local = base + u32(at + 42);
        if (u32(local) != 0x04034b50) return null;
        const start = local + 30 + u16(local + 26) + u16(local + 28);
        entries.push({
          name: new TextDecoder().decode(bytes.subarray(at + 46, nameEnd)),
          encrypted: (u16(at + 8) & 1) != 0,
          method: u16(at + 10),
          crc: u32(at + 16),
          packed: bytes.subarray(start, start + u32(at + 20)),
          size: u32(at + 24),
        });
        at = nameEnd + u16(at + 30) + u16(at + 32);
      }
    } catch (e) {                                   // an offset outside the file
      return null;
    }
    return entries;
  }

  async function unzip(entry, zipName) {
    const advice = 'Unpack the zip on your computer and use the ROM file itself.';
    if (entry.encrypted) fail(`${zipName} is locked with a password. ${advice}`, 'That zip has a password');
    let data = entry.packed;
    if (entry.method == 8) {
      let inflate;
      try {
        inflate = new DecompressionStream('deflate-raw');
      } catch (e) {                                 // an older browser
        fail(`This browser cannot open zip files. ${advice}`, 'Unpack the zip first');
      }
      try {
        const stream = new Blob([data]).stream().pipeThrough(inflate);
        data = new Uint8Array(await new Response(stream).arrayBuffer());
      } catch (e) {
        fail(`${zipName} is damaged and cannot be opened.`, 'That zip is damaged');
      }
    } else if (entry.method != 0) {
      fail(`${zipName} is packed in a way this converter does not know. ${advice}`, 'Unpack the zip first');
    }
    if (data.length != entry.size || crc32(data) != entry.crc) {
      fail(`${zipName} is damaged and cannot be opened.`, 'That zip is damaged');
    }
    return data;
  }

  async function findRom(bytes, name) {
    const what = name ? `"${name}"` : 'This file';
    if (startsWith(bytes, 0x37, 0x7a, 0xbc, 0xaf) || startsWith(bytes, 0x52, 0x61, 0x72, 0x21)) {
      fail(`${what} is a 7z or rar archive. Unpack it on your computer and use the ROM file inside.`, 'Unpack it first');
    }
    if (!startsWith(bytes, 0x50, 0x4b)) return checkRom(bytes, what);
    const entries = zipEntries(bytes);
    if (!entries) {
      fail(`${what} cannot be opened: it is damaged or an unusual kind of zip. Unpack it on your computer and use ` +
           'the ROM file inside.', 'That zip can\u2019t be opened');
    }
    let brief = 'That zip has no ROM in it';
    let problem = `${what} does not have a ROM of ${GAME} in it: no file in it is ${number(ROM_SIZE)} bytes long.`;
    for (const entry of entries) {
      if (!isRomSize(entry.size)) continue;
      try {
        return checkRom(await unzip(entry, what), `"${entry.name}" in ${what}`);
      } catch (e) {
        ({message: problem, brief} = e);
      }
    }
    return fail(problem, brief);
  }

  // ---- reading the ROM ----

  // Addresses are the SNES's own, as in zelda3's tool: a bank and an address from 0x8000 to 0xffff in it. The ROM
  // holds the 32 KB of each bank one after the other, so data that runs over a bank's end goes on in the file.
  class Rom {
    constructor(bytes) { this.data = bytes; }
    offset(ea) { return (ea >> 16 & 0x7f) * 0x8000 + (ea & 0x7fff); }
    u8(ea) { return this.data[this.offset(ea)]; }
    u16(ea) { return this.u8(ea) | this.u8(ea + 1) << 8; }
    u24(ea) { return this.u16(ea) | this.u8(ea + 2) << 16; }
    bytes(ea, n) { return this.data.subarray(this.offset(ea), this.offset(ea) + n); }
    words(ea, n) { return Uint16Array.from({length: n}, (_, i) => this.u16(ea + i * 2)); }

    // Records of 3 bytes from `ea` to the end mark
    triples(ea, isEnd) {
      const out = [];
      for (; !isEnd(ea); ea += 3) out.push(this.u8(ea), this.u8(ea + 1), this.u8(ea + 2));
      return out;
    }

    // One stream of the game's compression: {data, size}, its contents and its length in the ROM.
    // A command is cccnnnnn, or 111cccnn nnnnnnnn for more than 32 bytes, and makes n + 1 bytes; ff ends the stream.
    // 0: the bytes that follow. 1: one byte repeated. 2: two bytes in turn. 3: a byte that counts up.
    // 4 to 7: a copy from earlier in the output; the offset is stored high byte first, in graphics low byte first.
    decompress(ea, lowFirst) {
      const start = this.offset(ea), src = this.data, out = [];
      let p = start;
      while (src[p] != 0xff) {
        let command = src[p] >> 5, n = src[p++] & 0x1f;
        if (command == 7) {
          command = n >> 2;
          n = (n & 3) << 8 | src[p++];
        }
        const a = src[p], b = src[p + 1], from = lowFirst ? b << 8 | a : a << 8 | b;
        for (let i = 0; i <= n; i++) {
          out.push(command == 0 ? src[p + i] : command == 1 ? a : command == 2 ? (i & 1 ? b : a) :
                   command == 3 ? a + i & 0xff : out[from + i]);
        }
        p += command == 0 ? n + 1 : command == 1 || command == 3 ? 1 : 2;
      }
      return {data: out, size: p + 1 - start};
    }

    // Compressed data stays compressed: the engine unpacks it.
    compressed(ea, lowFirst) { return this.bytes(ea, this.decompress(ea, lowFirst).size); }
  }

  const range = (n, f) => Array.from({length: n}, (_, i) => f(i));

  // Several arrays in one asset: where each one but the first starts, the arrays, then the number of the last one.
  // The offsets are 16-bit if they fit; if not they are 32-bit, and 8192 is added to the number.
  function pack(arrays) {
    const starts = [];
    let size = 0;
    for (const a of arrays) {
      starts.push(size);
      size += a.length;
    }
    const wide = starts[starts.length - 1] >= 0x10000 || arrays.length > 8192, width = wide ? 4 : 2;
    const out = new Uint8Array((arrays.length - 1) * width + size + 2), view = new DataView(out.buffer);
    let at = 0;
    for (const s of starts.slice(1)) {
      if (wide) view.setUint32(at, s, true); else view.setUint16(at, s, true);
      at += width;
    }
    for (const a of arrays) {
      out.set(a, at);
      at += a.length;
    }
    view.setUint16(at, arrays.length - 1 + (wide ? 8192 : 0), true);
    return out;
  }

  // ---- music and sound effects ----

  // The game's sound banks, with the parts of them that nothing in the bank points to.
  const SOUND_BANKS = {
    intro: {ea: 0x998000, phrases: [0xd878, 0xd8a8, 0xd8b8, 0xdf11, 0xe37c], patterns: []},
    indoor: {ea: 0x9b8000, phrases: [0xdc5e, 0xdc6e, 0xe94a], patterns: [0xe905]},
    ending: {ea: 0x9ad380, phrases: [0x2a10], patterns: []},
  };
  const EXTRA_SFX = [0x1a5b, 0x1d1c, 0x1ee2, 0x1f13, 0x252d, 0x2533, 0x26a2, 0x277e, 0x279d, 0x27c9, 0x27f6, 0x2807,
                     0x2818, 0x2829, 0x2831, 0x284a];
  // How many bytes follow the music commands e0 to fa, and the commands of a sound effect
  const MUSIC_ARGS = [1, 1, 2, 3, 0, 1, 2, 1, 2, 1, 1, 3, 0, 1, 2, 3, 1, 3, 3, 0, 1, 3, 0, 3, 3, 3, 1];
  const SFX_ARGS = {0xe0: 1, 0xf1: 3, 0xf9: 4};

  // A bank is a list of blocks for the sound chip's 64 KB of memory: length, address, bytes; a length of 0 ends it.
  // The asset is a list of the same form, but it holds only what the songs, effects and samples use. So this loads the
  // bank, follows everything from the lists at its start, and writes the memory that was reached.
  function soundBank(rom, name) {
    const bank = SOUND_BANKS[name];
    const mem = new Uint8Array(0x10000), loaded = new Uint8Array(0x10000), used = new Uint8Array(0x10001);
    for (let p = rom.offset(bank.ea); ;) {
      const [n, to] = [rom.data[p] | rom.data[p + 1] << 8, rom.data[p + 2] | rom.data[p + 3] << 8];
      if (n == 0) break;
      mem.set(rom.data.subarray(p + 4, p + 4 + n), to);
      loaded.fill(1, to, to + n);
      p += 4 + n;
    }
    const u16 = at => mem[at] | mem[at + 1] << 8;
    const use = (from, to) => used.fill(1, from, to);
    const done = new Set();
    // An address can be 0 (none) or belong to another bank that stays in memory.
    const follow = (part, at) => {
      if (at == 0 || !loaded[at] || done.has(at)) return;
      done.add(at);
      part(at);
    };

    // A song is a list of phrases. A number below 0x100 repeats part of it, and the address to go back to follows.
    function song(at) {
      let p = at;
      for (; u16(p) != 0; p += 2) {
        if (u16(p) < 0x100) p += 2; else follow(phrase, u16(p));
      }
      use(at, p + 2);
    }
    // A phrase has a pattern for each of the 8 channels.
    function phrase(at) {
      use(at, at + 16);
      for (let i = 0; i < 8; i++) follow(pattern, u16(at + i * 2));
    }
    // A pattern is a list of notes and commands. Before one can come its length, and after that its volume, both
    // below 0x80. A pattern without an end mark of its own runs on into the next one.
    function pattern(at) {
      let p = at;
      for (let c; (c = mem[p++]) != 0;) {
        for (let i = 0; i < 2 && c < 0x80; i++) c = mem[p++];
        if (c == 0xef) follow(pattern, u16(p));       // calls another pattern
        if (c >= 0xe0) p += MUSIC_ARGS[c - 0xe0];
      }
      use(at, p);
    }
    // A sound effect is the same, with a volume for each side; ff ends it too, and starts it again.
    function effect(at) {
      let p = at;
      for (let c; (c = mem[p++]) != 0;) {
        for (let i = 0; i < 3 && c < 0x80; i++) c = mem[p++];
        if (c == 0xff) break;
        p += SFX_ARGS[c] || 0;
      }
      use(at, p);
    }

    const songs = name == 'intro' ? u16(0xd000) - 0xd000 >> 1 : 35;
    use(0xd000, 0xd000 + songs * 2);
    for (let i = 0; i < songs; i++) follow(song, u16(0xd000 + i * 2));
    bank.phrases.forEach(at => follow(phrase, at));
    bank.patterns.forEach(at => follow(pattern, at));

    if (name == 'intro') {
      // Three lists of effects: their addresses, then a byte each for the effect after it, then one for the echo
      // (the first list has no echo).
      for (const [list, n, size] of [[0x17c0, 32, 3], [0x1820, 63, 4], [0x191c, 63, 4]]) {
        use(list, list + n * size);
        for (let i = 0; i < n; i++) follow(effect, u16(list + i * 2));
      }
      EXTRA_SFX.forEach(at => follow(effect, at));
      // 25 samples: a table of start and loop addresses, and blocks of 9 bytes; bit 0 marks a sample's last block.
      for (let i = 0; i < 25; i++) {
        const start = u16(0x3c00 + i * 4);
        let p = start;
        while (!(mem[p] & 1)) p += 9;
        use(start, p + 9);
      }
      use(0x3c00, 0x3c70);                            // the sample table, 25 of its 28 entries in use
      use(0x3d00, 0x3dae);                            // 25 instruments, 8 note lengths, 16 note volumes
      use(0x3e00, 0x3e00 + 25 * 9);                   // the instruments of the effects
    }

    const out = [];
    for (let at = 0; at < 0x10000;) {
      if (!used[at]) { at++; continue; }
      const n = used.indexOf(0, at) - at;
      out.push(n & 0xff, n >> 8, at & 0xff, at >> 8);
      for (const end = at + n; at < end; at++) out.push(mem[at]);
    }
    out.push(0, 0);
    return out;
  }

  // ---- dungeons ----

  const ROOMS = 320;

  // One layer of a room: objects of 3 bytes, ending with ff ff, or with f0 ff and then doors of 2 bytes and ff ff.
  // The door mark is dropped if no doors follow it, except in a room's last layer, which always has one.
  // Appends the layer to `out`; returns the address after it and where in `out` its doors are.
  function roomLayer(rom, ea, out, isLast) {
    const objects = rom.triples(ea, p => rom.u16(p) == 0xffff || rom.u16(p) == 0xfff0), doors = [];
    ea += objects.length;
    if (rom.u16(ea) == 0xfff0) {
      for (ea += 2; rom.u16(ea) != 0xffff; ea += 2) doors.push(rom.u8(ea), rom.u8(ea + 1));
    }
    out.push(...objects);
    if (doors.length || isLast) out.push(0xf0, 0xff);
    const doorsAt = out.length;
    out.push(...doors, 0xff, 0xff);
    return {next: ea + 2, doorsAt};
  }

  // The header of a room: 14 bytes
  function roomHeader(rom, room) {
    const ea = 0x40000 | rom.u16(0x4f502 + room * 2);
    if (ea == 0x4ffef) return new Uint8Array(14);     // the last bytes of the bank: the room is not in use
    const header = Uint8Array.from(rom.bytes(ea, 14));
    header[8] &= 3;                                   // the floor a staircase leads to; the other bits have no use
    return header;
  }

  // Appends `item` to `out`, sharing as many bytes as `out` ends with and `item` starts with; returns where it is.
  function appendShared(out, item) {
    let n = Math.min(item.length, out.length);
    while (!item.subarray(0, n).every((b, i) => b == out[out.length - n + i])) n--;
    out.push(...item.subarray(n));
    return out.length - item.length;
  }

  // The ways into a dungeon, and the places a saved game starts: [name, entrances, starting points, bytes each]
  const ENTRANCE_TABLES = [
    ['rooms', 0x82c813, 0x82db6e, 2],
    ['relativeCoords', 0x82c91d, 0x82db7c, 8],
    ['scrollX', 0x82cd45, 0x82dbb4, 2],
    ['scrollY', 0x82ce4f, 0x82dbc2, 2],
    ['playerX', 0x82d063, 0x82dbde, 2],
    ['playerY', 0x82cf59, 0x82dbd0, 2],
    ['cameraX', 0x82d277, 0x82dbfa, 2],
    ['cameraY', 0x82d16d, 0x82dbec, 2],
    ['blockset', 0x82d381, 0x82dc08, 1],
    ['floor', 0x82d406, 0x82dc0f, 1],
    ['palace', 0x82d48b, 0x82dc16, 1],
    ['doorwayOrientation', 0x82d510, null, 1],
    ['startingBg', 0x82d595, 0x82dc1d, 1],
    ['quadrant1', 0x82d61a, 0x82dc24, 1],
    ['quadrant2', 0x82d69f, 0x82dc2b, 1],
    ['doorSettings', 0x82d724, 0x82dc32, 2],
    ['entrance', null, 0x82dc40, 1],
    ['musicTrack', 0x82d82e, 0x82dc4e, 1],
  ];

  function dungeonRooms(rom, add) {
    const data = [], headers = [];
    const [offsets, doorOffsets, headerOffsets] = range(3, () => new Uint16Array(ROOMS));
    for (let room = 0; room < ROOMS; room++) {
      let ea = rom.u24(0x1f8000 + room * 3);
      offsets[room] = data.length;
      data.push(rom.u8(ea), rom.u8(ea + 1));          // floors, layout
      ea += 2;
      for (let layer = 0; layer < 3; layer++) {
        const {next, doorsAt} = roomLayer(rom, ea, data, layer == 2);
        ea = next;
        doorOffsets[room] = doorsAt;
      }
      headerOffsets[room] = appendShared(headers, roomHeader(rom, room));
    }
    add('kDungeonRoom', data);
    add('kDungeonRoomOffs', offsets);
    add('kDungeonRoomDoorOffs', doorOffsets);
    add('kDungeonRoomHeaders', headers);
    add('kDungeonRoomHeadersOffs', headerOffsets);

    // 168 chests: the room (bit 15: a big chest) and what is in it, in the order of the rooms
    const chests = range(168, i => rom.bytes(0x81e96e + i * 3, 3));
    const chestRoom = c => c[0] | (c[1] & 0x7f) << 8;
    add('kDungeonRoomChests', chests.sort((a, b) => chestRoom(a) - chestRoom(b)).flatMap(c => [...c]));
    add('kDungeonRoomTeleMsg', rom.words(0x87f61d, ROOMS));
    add('kDungeonPitsHurtPlayer', rom.words(0x80990c, 57).sort());

    for (const [prefix, n, column] of [['kEntranceData_', 133, 1], ['kStartingPoint_', 7, 2]]) {
      for (const table of ENTRANCE_TABLES) {
        const [name, size] = [table[0], table[3]];
        if (name == 'entrance') {
          if (column == 2) add(prefix + name, Uint8Array.from(rom.words(table[2], n)));    // words in the ROM
        } else {
          add(prefix + name, table[column] ? rom.bytes(table[column], n * size) : new Uint8Array(n * size));
        }
      }
    }

    // Room layouts and overlays: single layers without doors
    for (const [name, ea, n] of [['kDungeonRoomDefault', 0x84ef2f, 8], ['kDungeonRoomOverlay', 0x84ecc0, 19]]) {
      const layers = [], starts = new Uint16Array(n);
      for (let i = 0; i < n; i++) {
        starts[i] = layers.length;
        roomLayer(rom, rom.u24(ea + i * 3), layers, false);
      }
      add(name, layers);
      add(name + 'Offs', starts);
    }

    // What is under pots and the like: a list for each room with position and item, ending with ff ff. The lists
    // follow the table of their offsets. Rooms without one get the end mark of the last list.
    const secretOffsets = new Uint16Array(ROOMS), secrets = [];
    for (let room = 0; room < ROOMS; room++) {
      const list = rom.triples(0x810000 | rom.u16(0x81db69 + room * 2), p => rom.u16(p) == 0xffff);
      if (!list.length) continue;
      secretOffsets[room] = ROOMS * 2 + secrets.length;
      secrets.push(...list, 0xff, 0xff);
    }
    const none = ROOMS * 2 + secrets.length - 2;
    add('kDungeonSecrets', [...secretOffsets].flatMap(at => [(at || none) & 0xff, (at || none) >> 8]).concat(secrets));

    add('kDungAttrsForTile_Offs', rom.words(0x8e9000, 21));
    add('kDungAttrsForTile', rom.bytes(0x8e902a, 1024));
    add('kMovableBlockDataInit', rom.words(0x84f1de, 198));
    add('kTorchDataInit', rom.words(0x84f36a, 144));
    add('kTorchDataJunk', rom.words(0x84f48a, 48));
  }

  // The sprites of each room: a byte for how they are sorted, then y, x and type of each, then ff. Rooms with none
  // and a 0 for the sorting share the empty list at the start.
  function dungeonSprites(rom, add) {
    const offsets = new Uint16Array(ROOMS), data = [0, 0xff];
    for (let room = 0; room < ROOMS; room++) {
      const ea = 0x890000 | rom.u16(0x89d62e + room * 2), sort = rom.u8(ea);
      const list = rom.triples(ea + 1, p => rom.u8(p) == 0xff);
      if (!list.length && sort == 0) continue;
      offsets[room] = data.length;
      data.push(sort, ...list, 0xff);
    }
    add('kDungeonSprites', data);
    add('kDungeonSpriteOffs', offsets);
  }

  // The maps of the dungeons: the rooms of each floor (0f: none), then a tile for each room that is there
  const FLOOR_LAYOUT_SIZES = [75, 125, 50, 75, 175, 75, 50, 75, 50, 200, 150, 75, 100, 200];

  function dungeonMaps(rom, add) {
    const layouts = FLOOR_LAYOUT_SIZES.map((n, i) => rom.bytes(0xa0000 | rom.u16(0x8af605 + i * 2), n));
    add('kDungMap_FloorLayout', pack(layouts));
    add('kDungMap_Tiles', pack(layouts.map((layout, i) =>
      rom.bytes(0xa0000 | rom.u16(0x8afbe4 + i * 2), layout.filter(b => b != 0x0f).length))));
  }

  // ---- graphics ----

  // Sheets of sprite and background tiles. The first 12 sprite sheets are not compressed.
  const SPRITE_SHEETS = [
    0x10f000, 0x10f600, 0x10fc00, 0x118200, 0x118800, 0x118e00, 0x119400, 0x119a00, 0x11a000, 0x11a600, 0x11ac00,
    0x11b200, 0x14fffc, 0x1585d4, 0x158ab6, 0x158fbe, 0x1593f8, 0x1599a6, 0x159f32, 0x15a3d7, 0x15a8f1, 0x15aec6,
    0x15b418, 0x15b947, 0x15bed0, 0x15c449, 0x15c975, 0x15ce7c, 0x15d394, 0x15d8ac, 0x15ddc0, 0x15e34c, 0x15e8e8,
    0x15ee31, 0x15f3a6, 0x15f92d, 0x15feba, 0x1682ff, 0x1688e0, 0x168e41, 0x1692df, 0x169883, 0x169cd0, 0x16a26e,
    0x16a275, 0x16a787, 0x16aa06, 0x16ae9d, 0x16b3ff, 0x16b87e, 0x16be6b, 0x16c13d, 0x16c619, 0x16cbbb, 0x16d0f1,
    0x16d641, 0x16d95a, 0x16dd99, 0x16e278, 0x16e760, 0x16ed25, 0x16f20f, 0x16f6b7, 0x16fa5f, 0x16fd29, 0x1781cd,
    0x17868d, 0x178b62, 0x178fd5, 0x179527, 0x17994b, 0x179ea7, 0x17a30e, 0x17a805, 0x17acf8, 0x17b2a2, 0x17b7f9,
    0x17bc93, 0x17c237, 0x17c78e, 0x17cd55, 0x17d2bc, 0x17d82f, 0x17dcec, 0x17e1cc, 0x17e36b, 0x17e842, 0x17eb38,
    0x17ed58, 0x17f06c, 0x17f4fd, 0x17fa39, 0x17ff86, 0x18845c, 0x1889a1, 0x188d64, 0x18919d, 0x189610, 0x189857,
    0x189b24, 0x189dd2, 0x18a03f, 0x18a4ed, 0x18a7ba, 0x18aedf, 0x18af0d, 0x18b520, 0x18b953,
  ];
  const BACKGROUND_SHEETS = [
    0x11b800, 0x11bce2, 0x11c15f, 0x11c675, 0x11cb84, 0x11cf4c, 0x11d2ce, 0x11d726, 0x11d9cf, 0x11dec4, 0x11e393,
    0x11e893, 0x11ed7d, 0x11f283, 0x11f746, 0x11fc21, 0x11fff2, 0x128498, 0x128a0e, 0x128f30, 0x129326, 0x129804,
    0x129d5b, 0x12a272, 0x12a6fe, 0x12aa77, 0x12ad83, 0x12b167, 0x12b51d, 0x12b840, 0x12bd54, 0x12c1c9, 0x12c73d,
    0x12cc86, 0x12d198, 0x12d6b1, 0x12db6a, 0x12e0ea, 0x12e6bd, 0x12eb51, 0x12f135, 0x12f6c5, 0x12fc71, 0x138129,
    0x138693, 0x138bad, 0x139117, 0x139609, 0x139b21, 0x13a074, 0x13a619, 0x13ab2b, 0x13b00c, 0x13b4f5, 0x13b9eb,
    0x13bebf, 0x13c3ce, 0x13c817, 0x13cb68, 0x13cfb5, 0x13d460, 0x13d8c2, 0x13dd7a, 0x13e266, 0x13e7af, 0x13ece5,
    0x13f245, 0x13f6f0, 0x13fc30, 0x1480e9, 0x14863b, 0x148a7c, 0x148f2a, 0x149346, 0x1497ed, 0x149cc2, 0x14a173,
    0x14a61d, 0x14ab5d, 0x14b083, 0x14b4bd, 0x14b94e, 0x14be0e, 0x14c291, 0x14c7ba, 0x14cce4, 0x14d1db, 0x14d6bd,
    0x14db77, 0x14ded1, 0x14e2ac, 0x14e754, 0x14ebae, 0x14ef4e, 0x14f309, 0x14f6f4, 0x14fa55, 0x14ff8c, 0x14ff93,
    0x14ff9a, 0x14ffa1, 0x14ffa8, 0x14ffaf, 0x14ffb6, 0x14ffbd, 0x14ffc4, 0x14ffcb, 0x14ffd2, 0x14ffd9, 0x14ffe0,
    0x14ffe7, 0x14ffee, 0x14fff5, 0x18b520, 0x18b953,
  ];

  function graphics(rom, add) {
    add('kSprGfx', pack(SPRITE_SHEETS.map((ea, i) => i < 12 ? rom.bytes(ea, 0x600) : rom.compressed(ea, true))));
    add('kBgGfx', pack(BACKGROUND_SHEETS.map(ea => rom.compressed(ea, true))));
  }

  // Tables that go across as they are: [name, address, size in bytes]
  const TABLES = [
    ['kOverworldMapGfx', 0x18c000, 0x4000],
    ['kLightOverworldTilemap', 0xac727, 4096],
    ['kDarkOverworldTilemap', 0xad727, 1024],
    ['kPredefinedTileData', 0x9b52, 6438 * 2],
    ['kMap16ToMap8', 0x8f8000, 3752 * 8],
    ['kGeneratedWishPondItem', 0x888450, 256],
    ['kGeneratedBombosArr', 0x8890fc, 256],
    ['kGeneratedEndSequence15', 0x8ead25, 256],
    ['kEnding_Credits_Text', 0x8eb178, 1989],
    ['kEnding_Credits_Offs', 0x8eb93d, 394 * 2],
    ['kEnding_MapData', 0x8eb038, 160 * 2],
    ['kEnding0_Offs', 0x8ec2e1, 17 * 2],
    ['kEnding0_Data', 0x8ebf4c, 917],
    ['kPalette_DungBgMain', 0x9bd734, 1800 * 2],
    ['kPalette_MainSpr', 0x9bd218, 120 * 2],
    ['kPalette_ArmorAndGloves', 0x9bd308, 75 * 2],
    ['kPalette_Sword', 0x9bd630, 12 * 2],
    ['kPalette_Shield', 0x9bd648, 12 * 2],
    ['kPalette_SpriteAux3', 0x9bd39e, 84 * 2],
    ['kPalette_MiscSprite_Indoors', 0x9bd446, 77 * 2],
    ['kPalette_SpriteAux1', 0x9bd4e0, 168 * 2],
    ['kPalette_OverworldBgMain', 0x9be6c8, 210 * 2],
    ['kPalette_OverworldBgAux12', 0x9be86c, 420 * 2],
    ['kPalette_OverworldBgAux3', 0x9be604, 98 * 2],
    ['kPalette_PalaceMapBg', 0x9be544, 96 * 2],
    ['kPalette_PalaceMapSpr', 0x9bd70a, 21 * 2],
    ['kHudPalData', 0x9bd660, 64 * 2],
    ['kOverworldMapPaletteData', 0x8adb27, 256 * 2],
  ];

  // Pictures for the title, menus and maps, as lists of writes to the screen: an address, a word with flags and the
  // length - 1, then the data, or for a fill (bit 14) one word of it. A byte of 0x80 or more ends the list.
  function tilemaps(rom, add) {
    [0xcdd6d, 0xce7bf, 0xce2a8, 0xce63c, 0xce456, 0xeda9c].forEach((ea, i) => {
      let p = ea;
      while (rom.u8(p) < 0x80) {
        const word = rom.u8(p + 2) << 8 | rom.u8(p + 3);
        p += 4 + (word & 0x4000 ? 2 : (word & 0x3fff) + 1);
      }
      add('kBgTilemap_' + i, rom.bytes(ea, p + 1 - ea));
    });
  }

  // ---- text ----

  // The messages lie in two parts of the ROM. In them, bytes below 0x67 are letters, 0x67 to 0x7f commands (7f ends the
  // message, a few have a number after them), 0x80 goes on to the second part, 0x88 and up are words from the
  // dictionary, and ff ends it all. Each message goes across without its end mark.
  function messages(rom) {
    const hasNumber = c => c >= 0x6b && c <= 0x6e || c >= 0x77 && c <= 0x7a;
    const all = [];
    let ea = 0x9c8000, start = ea;
    for (let c; (c = rom.u8(ea)) != 0xff;) {
      if (c == 0x80) {
        ea = start = 0x8edf40;
      } else if (c == 0x7f) {
        all.push(rom.bytes(start, ea - start));
        start = ++ea;
      } else {
        ea += hasNumber(c) ? 2 : 1;
      }
    }
    return all;
  }

  function dialogue(rom, add) {
    // 97 words, found with a table of where they start and the last one ends
    const word = i => 0x8e0000 | rom.u16(0x8ec703 + i * 2);
    const dictionary = range(97, i => rom.bytes(word(i), word(i + 1) - word(i)));
    // The file has room for more languages: each has its texts, its font (256 characters and the widths of those in
    // use), and its name with the numbers of its texts and font and a flag for another text format.
    add('kDialogue', pack([pack([pack(dictionary), pack(messages(rom))])]));
    add('kDialogueFont', pack([pack([rom.bytes(0x8e8000, 256 * 16), rom.bytes(0x8ecadf, 99)])]));
    add('kDialogueMap', pack([pack([new TextEncoder().encode('us'), [0, 0, 0]])]));
  }

  // ---- the overworld ----

  // Where the bird and the whirlpools take you: 9 and 8 places
  const TRAVEL_TABLES = {
    kBirdTravel_ScreenIndex: 0x82eae5, kBirdTravel_Map16LoadSrcOff: 0x82eb07,
    kBirdTravel_ScrollX: 0x82eb4b, kBirdTravel_ScrollY: 0x82eb29,
    kBirdTravel_LinkXCoord: 0x82eb8f, kBirdTravel_LinkYCoord: 0x82eb6d,
    kBirdTravel_CameraXScroll: 0x82ebd3, kBirdTravel_CameraYScroll: 0x82ebb1,
  };
  // 79 ways out of houses and dungeons
  const EXIT_TABLES = {
    kExitDataRooms: 0x82dd8a, kExitData_Map16LoadSrcOff: 0x82de77,
    kExitData_ScrollX: 0x82dfb3, kExitData_ScrollY: 0x82df15,
    kExitData_XCoord: 0x82e0ef, kExitData_YCoord: 0x82e051,
    kExitData_CameraXScroll: 0x82e22b, kExitData_CameraYScroll: 0x82e18d,
    kExitData_NormalDoor: 0x82e367, kExitData_FancyDoor: 0x82e405,
  };
  // More about the exits to rooms 0x180 to 0x18f, the special areas: words, then bytes
  const SPECIAL_EXIT_WORDS = {
    kSpExit_Top: 0x82e6e1, kSpExit_Bottom: 0x82e701, kSpExit_Left: 0x82e721, kSpExit_Right: 0x82e741,
    kSpExit_Tab4: 0x82e761, kSpExit_Tab5: 0x82e7a1, kSpExit_Tab6: 0x82e781, kSpExit_Tab7: 0x82e7c1,
    kSpExit_LeftEdgeOfMap: 0x82e7e1,
  };
  const SPECIAL_EXIT_BYTES = {
    kSpExit_Dir: 0x82e801, kSpExit_SprGfx: 0x82e811, kSpExit_AuxGfx: 0x82e821, kSpExit_PalBg: 0x82e831,
    kSpExit_PalSpr: 0x82e841,
  };

  function overworld(rom, add) {
    for (const [name, ea] of [['kOverworld_Hibytes_Comp', 0x82f94d], ['kOverworld_Lobytes_Comp', 0x82fb2d]]) {
      add(name, pack(range(160, i => rom.compressed(rom.u24(ea + i * 3), false))));
    }

    // The world is 160 screens: 64 light, 64 dark, 32 special. An area is one screen or 2 x 2 of them, and is known by
    // its first screen. (0x82a5ec: the first screen of each screen's area; 0x82f88d: 1 for areas of one screen.)
    const areas = range(160, i => i).filter(i => i >= 128 || rom.u8(0x82a5ec + (i & 63)) == (i & 63));
    const isSmall = new Uint8Array(192);
    for (const i of areas) isSmall[i] = rom.u8(0x82f88d + i);
    add('kOverworldMapIsSmall', isSmall);

    // In a table with an entry for each screen, the entry of an area goes to all its screens.
    const put = (table, area, at, value) => {
      const screens = area < 128 && !isSmall[area] ? [0, 1, 8, 9] : [0];
      for (const s of screens) table[at + s] = value;
    };
    // Such a table with several parts: [first area, end, where in the table the first area is]
    const areaTable = (name, table, ea, parts) => {
      const values = table instanceof Uint16Array ? rom.words(ea, table.length) : rom.bytes(ea, table.length);
      for (const [first, end, base] of parts) {
        for (const i of areas) if (i >= first && i < end) put(table, i, i - first + base, values[i - first + base]);
      }
      add(name, table);
    };
    areaTable('kOverworldAuxTileThemeIndexes', new Uint8Array(128), 0x80fc9c, [[0, 128, 0]]);
    areaTable('kOverworldBgPalettes', new Uint8Array(136), 0x80fd1c, [[0, 136, 0]]);
    areaTable('kOverworld_SignText', new Uint16Array(128), 0x87f51d, [[0, 128, 0]]);
    // Music: the light world at four stages of the story, then the other screens
    areaTable('kOwMusicSets', new Uint8Array(256), 0x82c303, [[0, 64, 0], [0, 64, 64], [0, 64, 128], [0, 64, 192]]);
    areaTable('kOwMusicSets2', new Uint8Array(96), 0x82c403, [[64, 160, 0]]);

    // The whirlpools are put in the order of the screens they lead to.
    const screen = i => rom.u16(0x82eae5 + i * 2);
    const travel = range(17, i => i).sort((a, b) => a < 9 || b < 9 ? a - b : screen(a) - screen(b) || a - b);
    for (const [name, ea] of Object.entries(TRAVEL_TABLES)) {
      add(name, Uint16Array.from(travel, i => rom.u16(ea + i * 2)));
    }
    add('kBirdTravel_Unk1', travel.map(i => rom.u8(0x82ebf5 + i * 2)));
    add('kBirdTravel_Unk3', travel.map(i => rom.u8(0x82ec17 + i * 2)));
    add('kWhirlpoolAreas', Uint16Array.from(travel.slice(9), i => rom.u16(0x82ecf8 + (i - 9) * 2)));

    add('kOverworld_Entrance_Area', rom.words(0x9bb96f, 129));
    add('kOverworld_Entrance_Pos', rom.words(0x9bba71, 129));
    add('kOverworld_Entrance_Id', rom.bytes(0x9bbb73, 129));

    // Holes to fall into, in the order of where they lead
    const holes = range(19, i => ({
      entrance: rom.u8(0x9bb84c + i), pos: rom.u16(0x9bb800 + i * 2), area: rom.u16(0x9bb826 + i * 2),
    })).sort((a, b) => a.entrance - b.entrance || a.pos - b.pos);
    add('kFallHole_Area', Uint16Array.from(holes, h => h.area));
    add('kFallHole_Pos', Uint16Array.from(holes, h => h.pos));
    add('kFallHole_Entrances', holes.map(h => h.entrance));

    add('kExitData_ScreenIndex', rom.bytes(0x82de28, 79));
    for (const [name, ea] of Object.entries(EXIT_TABLES)) add(name, rom.words(ea, 79));
    add('kExitData_Unk1', rom.bytes(0x82e2c9, 79));
    add('kExitData_Unk3', rom.bytes(0x82e318, 79));

    // Special areas that no exit leads to stay 0.
    const isUsed = range(16, i => rom.words(EXIT_TABLES.kExitDataRooms, 79).includes(0x180 + i));
    for (const [name, ea] of Object.entries(SPECIAL_EXIT_WORDS)) {
      add(name, rom.words(ea, 16).map((v, i) => isUsed[i] ? v : 0));
    }
    for (const [name, ea] of Object.entries(SPECIAL_EXIT_BYTES)) {
      add(name, rom.bytes(ea, 16).map((v, i) => isUsed[i] ? v : 0));
    }

    // What is under bushes and stones, as in the dungeons, but with the offsets in a table of their own
    const secretOffsets = new Uint16Array(128), secrets = [], hasSecrets = new Uint8Array(128);
    for (const i of areas.filter(i => i < 128)) {
      const list = rom.triples(0x9b0000 | rom.u16(0x9bc2f9 + i * 2), p => rom.u16(p) == 0xffff);
      if (!list.length) continue;
      put(secretOffsets, i, i, secrets.length);
      put(hasSecrets, i, i, 1);
      secrets.push(...list, 0xff, 0xff);
    }
    add('kOverworldSecrets_Offs', secretOffsets.map((at, i) => hasSecrets[i] ? at : secrets.length - 2));
    add('kOverworldSecrets', secrets);

    // Sprites: y, x and type of each, then ff. Three tables of 144 offsets, for the stages of the story. The light
    // world has a list for each stage; the other areas have one, for the last two. Offset 0 is an empty list.
    const offsets = new Uint16Array(144 * 3), sprites = [0xff];
    for (const [first, end, ea, stages] of [[0, 64, 0x89c881, [0]], [0, 64, 0x89c901, [1]], [0, 64, 0x89ca21, [2]],
                                            [64, 144, 0x89ca21, [1, 2]]]) {
      for (const i of areas.filter(i => i >= first && i < end)) {
        const list = rom.triples(0x890000 | rom.u16(ea + i * 2), p => rom.u8(p) == 0xff);
        if (!list.length) continue;
        for (const stage of stages) offsets[stage * 144 + i] = sprites.length;
        sprites.push(...list, 0xff);
      }
    }
    add('kOverworldSpriteOffs', offsets);
    add('kOverworldSprites', sprites);
    const stages = [[0, 64, 0], [0, 64, 64], [0, 64, 128], [64, 128, 192]];
    areaTable('kOverworldSpriteGfx', new Uint8Array(256), 0x80fa41, stages);
    areaTable('kOverworldSpritePalettes', new Uint8Array(256), 0x80fb41, stages);
    add('kMap8DataToTileAttr', rom.bytes(0x8e9459, 512));
    add('kSomeTileAttr', rom.bytes(0x9bf110, 3824));
  }

  // ---- the game data file ----

  // A 16-byte name, the SHA-256 of the assets' names (the engine compares both with its own), 32 zeros, the number of
  // assets and the size of the names, the size of each asset, the names, then the assets, each on a multiple of 4.
  // Everything is little-endian. The engine finds an asset by its number, so the order matters.
  function writeAssets(assets) {
    const names = new TextEncoder().encode(assets.map(a => a.name + '\0').join(''));
    let size = 88 + assets.length * 4 + names.length;
    for (const a of assets) {
      a.at = size + 3 & ~3;
      size = a.at + a.data.length;
    }
    const out = new Uint8Array(size), view = new DataView(out.buffer);
    out.set(new TextEncoder().encode('Zelda3_v0     \n\0'));
    out.set(sha256(names), 16);
    view.setUint32(80, assets.length, true);
    view.setUint32(84, names.length, true);
    assets.forEach((a, i) => view.setUint32(88 + i * 4, a.data.length, true));
    out.set(names, 88 + assets.length * 4);
    for (const a of assets) out.set(a.data, a.at);
    return out;
  }

  function makeAssets(romBytes) {
    const rom = new Rom(romBytes), assets = [];
    const add = (name, data) => {
      if (data instanceof Uint16Array) data = [...data].flatMap(v => [v & 0xff, v >> 8]);
      assets.push({name, data});
    };
    for (const name of ['intro', 'indoor', 'ending']) add('kSoundBank_' + name, soundBank(rom, name));
    dungeonRooms(rom, add);
    add('kEnemyDamageData', rom.decompress(0x83e800, false).data);
    add('kLinkGraphics', rom.bytes(0x108000, 0x7000));
    dungeonSprites(rom, add);
    [0x838000, 0x83b400, 0x848000, 0x84b400].forEach((ea, i) => add('kMap32ToMap16_' + i, rom.bytes(ea, 2218 * 6)));
    graphics(rom, add);
    for (const [name, ea, size] of TABLES) add(name, rom.bytes(ea, size));
    dialogue(rom, add);
    dungeonMaps(rom, add);
    tilemaps(rom, add);
    overworld(rom, add);
    return writeAssets(assets);
  }

  // ---- the cartridge ----

  // A DragonFS 2.1 image, libdragon's file system, of `files` ({name: bytes}) in one folder, as libdragon's mkdfs
  // makes it. All numbers are big-endian, and everything starts on an even offset.
  function dragonFs(files) {
    const text = s => new TextEncoder().encode(s + '\0');
    const parts = [], words = [];
    let size = 0;
    const alloc = data => {
      const at = size;
      parts.push([at, data]);
      size += data.length + (data.length & 1);
      return at;
    };
    const put = (at, ...values) => values.forEach((v, i) => words.push([at + i * 4, v]));
    // An entry is 12 bytes and a name: the next entry, flags and size, where the data is.
    const entry = name => alloc(new Uint8Array([...new Uint8Array(12), ...text(name)]));

    const root = entry('DragonFS 2.1'), listed = [];
    let previous = 0;
    for (const name of Object.keys(files).sort()) {
      const at = entry(name), data = alloc(files[name]);
      put(at + 4, files[name].length, data);
      if (previous) put(previous, at);
      previous = at;
      const hash = text(name).slice(0, -1).reduce((h, c) => Math.imul(h, 31) + (c << 24 >> 24) >>> 0, 0);
      listed.push({hash, name: text(name), data, size: files[name].length});
    }
    // The lookup table: the number of files and where their names are, then for each file, in the order of the
    // hashes, its hash, name (length and offset), data and size
    listed.sort((a, b) => a.hash - b.hash);
    const tableSize = 8 + listed.length * 16, table = alloc(new Uint8Array(tableSize)), names = size;
    put(root, tableSize, 0xffffffff, table);
    put(table, listed.length, names);
    listed.forEach((f, i) => {
      put(table + 8 + i * 16, f.hash, f.name.length << 20 | alloc(f.name) - names, f.data, f.size);
    });

    const image = new Uint8Array(size), view = new DataView(image.buffer);
    for (const [at, data] of parts) image.set(data, at);
    for (const [at, value] of words) view.setUint32(at, value);
    return image;
  }

  const SLOT = 0x10000, SLOTS = 16;
  const PAYLOAD_MAGIC = [...'S64PAYLD'].map(c => c.charCodeAt(0));
  const u32be = (bytes, at) => new DataView(bytes.buffer, bytes.byteOffset + at, 4).getUint32(0);

  // Where the last file in the engine ROM's table of contents (libdragon's) ends, or null if there is no table
  function tocEnd(rom) {
    for (let at = 0x1000; at < 0x5000 && at + 16 <= rom.length; at += 16) {
      if (u32be(rom, at) != 0x544f4330) continue;     // TOC0
      const entrySize = u32be(rom, at + 12) >>> 16, entries = u32be(rom, at + 12) & 0xffff;
      let end = at + u32be(rom, at + 8);
      for (let e = at + 16, i = 0; i < entries; i++, e += entrySize) {
        if (e + 8 > rom.length) return null;
        end = Math.max(end, u32be(rom, e) + u32be(rom, e + 4));
      }
      return end;
    }
    return null;
  }

  // The engine ROM, zeros to a multiple of 64 KB, a 64-byte header, `blob`, zeros to a multiple of 512. The engine
  // looks for the header in 16 places, from the first multiple of 64 KB after its own files (snes64/n64/payload.h).
  function appendPayload(engine, blob, kind, version) {
    const end = engine.length > 0x1000 && u32be(engine, 0) == 0x80371240 ? tocEnd(engine) : null;
    if (end === null) fail('The engine file is not an engine ROM for this converter (a .z64 file).');
    const up = n => Math.ceil(n / SLOT) * SLOT, first = up(end), place = up(engine.length);
    if (place < first || place >= first + SLOTS * SLOT) {
      fail('The engine file is damaged: the game would not find its data in it.');
    }
    for (let at = engine.indexOf(PAYLOAD_MAGIC[0], first); at >= 0; at = engine.indexOf(PAYLOAD_MAGIC[0], at + 1)) {
      if (PAYLOAD_MAGIC.every((c, i) => engine[at + i] == c)) {
        fail('The engine file already has game data in it. Use the engine ROM without game data.');
      }
    }
    const out = new Uint8Array(Math.ceil((place + 64 + blob.length) / 512) * 512);
    const head = new DataView(out.buffer, place, 64);
    out.set(engine);
    out.set(PAYLOAD_MAGIC, place);
    [1, 64, blob.length, crc32(blob)].forEach((v, i) => head.setUint32(8 + i * 4, v));    // layout, header size, ...
    out.set(new TextEncoder().encode(kind), place + 24);
    head.setUint32(48, version);
    head.setUint32(52, crc32(out.subarray(place, place + 52)));
    out.set(blob, place + 64);
    return out;
  }

  function makeCartridge(engine, assets) {
    const crc = crc32(assets).toString(16).padStart(8, '0');
    const config = `mode=game\npath=new\nassets_crc=${crc}\nrenderer=s64\ndsp=rspv\n`;
    const image = dragonFs({'zelda3_assets.dat': assets, 'payload.cfg': new TextEncoder().encode(config)});
    return appendPayload(engine, image, 'zelda3', 1);
  }

  // The first three are for the page; the rest are for web/test.js.
  return {findRom, makeAssets, makeCartridge, dragonFs, appendPayload, crc32, sha1, sha256};
})();

if (typeof module != 'undefined') module.exports = Converter;
