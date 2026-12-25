#!/usr/bin/env node
// Checks web/convert.js. Prints a line for each check; the exit code is 1 if one fails.
//
//   node web/test.js [ROM] [ENGINE.z64]
//
//   without arguments   what needs no game data: refused files, zips, checksums, the file system image, the payload
//   ROM                 also the game data file made from the ROM (.sfc, .smc or .zip): its size, crc32 and contents
//   ENGINE.z64          also the cartridge made with this engine ROM. If the finished cartridge of the same build is
//                       beside it (NAME.z64 for NAME-engine.z64), the two must be the same.
'use strict';
const crypto = require('crypto');
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const zlib = require('zlib');
const Converter = require('./convert.js');

const ASSETS_SIZE = 683888, ASSETS_CRC = 0x1de3741f;
const ROM_SIZE = 0x100000;
let failures = 0;

function check(what, ok, detail) {
  if (!ok) failures++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${!ok && detail !== undefined ? `: ${detail}` : ''}`);
}

const hex = n => n.toString(16).padStart(8, '0');
const same = (a, b) => Buffer.compare(Buffer.from(a), Buffer.from(b)) == 0;
const pattern = n => Uint8Array.from({length: n}, (_, i) => i * 7);    // made-up contents
const ascii = s => new TextEncoder().encode(s);

// Passes if `run` throws an Error whose message has all of `parts` in it.
async function refused(what, run, ...parts) {
  try {
    await run();
  } catch (e) {
    const missing = parts.filter(p => !e.message.includes(p));
    return check(what, e.constructor == Error && !missing.length, e.stack);
  }
  check(what, false, 'accepted');
}

// A zip of `files`: {name, data, stored, and changes to the fields: method, flags, crc}
function zip(files, comment = '') {
  const locals = [], central = [];
  let offset = 0;
  for (const f of files) {
    const name = Buffer.from(f.name), packed = f.stored ? Buffer.from(f.data) : zlib.deflateRawSync(f.data);
    const fields = Buffer.alloc(26);                // the part that both headers have
    fields.writeUInt16LE(20, 0);
    fields.writeUInt16LE(f.flags || 0, 2);
    fields.writeUInt16LE(f.method !== undefined ? f.method : f.stored ? 0 : 8, 4);
    fields.writeUInt32LE(f.crc !== undefined ? f.crc : Converter.crc32(f.data), 10);
    fields.writeUInt32LE(packed.length, 14);
    fields.writeUInt32LE(f.data.length, 18);
    fields.writeUInt16LE(name.length, 22);
    const tail = Buffer.alloc(14);
    tail.writeUInt32LE(offset, 10);
    locals.push(Buffer.from('PK\x03\x04'), fields, name, packed);
    central.push(Buffer.from('PK\x01\x02\x14\x00'), fields, tail, name);
    offset += 30 + name.length + packed.length;
  }
  const directory = Buffer.concat(central), end = Buffer.alloc(22);
  end.write('PK\x05\x06');
  end.writeUInt16LE(files.length, 8);
  end.writeUInt16LE(files.length, 10);
  end.writeUInt32LE(directory.length, 12);
  end.writeUInt32LE(offset, 16);
  end.writeUInt16LE(comment.length, 20);
  return new Uint8Array(Buffer.concat([...locals, directory, end, Buffer.from(comment)]));
}

function checkScript() {
  const context = vm.createContext({TextEncoder});
  vm.runInContext(fs.readFileSync(path.join(__dirname, 'convert.js'), 'utf8'), context);
  const added = Object.keys(context).filter(k => k != 'TextEncoder');
  check('as a plain script it defines Converter and nothing else', added.join() == 'Converter', added.join());
}

function checkSums() {
  const lengths = [0, 1, 55, 56, 63, 64, 65, 1000];
  const node = (kind, data) => crypto.createHash(kind).update(data).digest('hex');
  check('SHA-1 and SHA-256 agree with Node\'s', lengths.every(n => {
    const data = pattern(n);
    return Converter.sha1(data).toLowerCase() == node('sha1', data) &&
           Buffer.from(Converter.sha256(data)).toString('hex') == node('sha256', data);
  }));
  check('crc32 gives its standard check value', Converter.crc32(ascii('123456789')) == 0xcbf43926);
}

async function checkRefusals() {
  const fake = pattern(ROM_SIZE), sum = crypto.createHash('sha1').update(fake).digest('hex').toUpperCase();
  const headered = Buffer.concat([Buffer.alloc(512, 1), fake]);
  const find = (data, name) => () => Converter.findRom(new Uint8Array(data), name);
  const notUsa = ['not the USA version', 'Legend of Zelda, The - A Link to the Past (USA)', sum];

  await refused('refuses a file of the wrong size', find(fake.subarray(0, 1000), 'a.sfc'),
                '"a.sfc"', '1,000 bytes', '1,048,576', '1,049,088');
  await refused('refuses an empty file without a name', find([]), 'This file', '0 bytes');
  await refused('refuses another ROM of the right size', find(fake, 'b.sfc'), '"b.sfc"', ...notUsa);
  await refused('looks past a copier header', find(headered, 'b.smc'), '"b.smc"', ...notUsa);

  // The SHA-1 in the message shows that the file came out of the zip whole.
  const readme = {name: 'readme.txt', data: ascii('hello')}, rom = {name: 'x/game.sfc', data: fake};
  const inZip = ['"x/game.sfc" in "c.zip"', ...notUsa];
  await refused('unpacks a deflated ROM', find(zip([readme, rom]), 'c.zip'), ...inZip);
  await refused('unpacks a stored ROM', find(zip([{...rom, stored: true}, readme]), 'c.zip'), ...inZip);
  await refused('unpacks a ROM with a copier header', find(zip([{...rom, data: headered}]), 'c.zip'), ...inZip);
  await refused('reads a zip with a comment', find(zip([rom], 'a comment'), 'c.zip'), ...inZip);
  const joined = Buffer.concat([Buffer.from('PK, something before the zip'), zip([rom])]);
  await refused('reads a zip with something before it', find(joined, 'c.zip'), ...inZip);

  await refused('refuses a zip without a ROM', find(zip([readme]), 'd.zip'), '"d.zip"', 'does not have a ROM');
  await refused('refuses an empty zip', find(zip([]), 'd.zip'), 'does not have a ROM');
  await refused('refuses a zip with a password', find(zip([{...rom, flags: 1}]), 'd.zip'), 'password', 'Unpack');
  await refused('refuses an unknown packing method', find(zip([{...rom, method: 14}]), 'd.zip'),
                'does not know', 'Unpack');
  await refused('refuses a zip with a wrong checksum', find(zip([{...rom, crc: 1}]), 'd.zip'), 'damaged');
  const broken = zip([rom]);
  broken.fill(0xff, 100, 200);
  await refused('refuses a zip with broken contents', find(broken, 'd.zip'), 'damaged');
  await refused('refuses a zip that is cut off', find(zip([rom]).subarray(0, -30), 'd.zip'), 'cannot be opened');
  await refused('refuses a 7z archive', find([0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c], 'e.7z'), '7z or rar', 'Unpack');
}

// The files of a DragonFS image, found both ways: by the chain of entries and by the lookup table
function readDragonFs(image) {
  const view = new DataView(image.buffer, image.byteOffset, image.length), u32 = at => view.getUint32(at);
  const text = at => Buffer.from(image.subarray(at, image.indexOf(0, at))).toString();
  const entrySize = name => 12 + name.length + 1 + (name.length + 1 & 1);
  const chain = {}, table = {}, hashes = [];
  for (let at = entrySize('DragonFS 2.1'); at; at = u32(at)) {
    chain[text(at + 12)] = image.subarray(u32(at + 8), u32(at + 8) + u32(at + 4));
  }
  const lookup = u32(8);
  for (let i = 0; i < u32(lookup); i++) {
    const [hash, name, data, size] = [0, 4, 8, 12].map(k => u32(lookup + 8 + i * 16 + k));
    hashes.push(hash);
    table[text(u32(lookup + 4) + (name & 0xfffff))] = image.subarray(data, data + size);
  }
  return {id: text(12), chain, table, inOrder: hashes.every((h, i) => !i || hashes[i - 1] <= h)};
}

function checkDragonFs() {
  // The crc32 of the images that libdragon's mkdfs and tools/make_cartridge.py make of the same files
  const sets = [
    [{'zelda3_assets.dat': pattern(68389), 'payload.cfg': ascii('mode=game\n')}, 0xe0c264b1],
    [{'a.bin': ascii('abc'), 'bb': ascii('1234'), 'ccc.dat': pattern(777), 'Zz': ascii('x')}, 0xdfdba178],
    [{'one': ascii('')}, 0xc7d3ecdd],
  ];
  sets.forEach(([files, crc], i) => {
    const image = Converter.dragonFs(files), read = readDragonFs(image), names = Object.keys(files);
    const holds = list => Object.keys(list).length == names.length && names.every(n => same(list[n], files[n]));
    check(`DragonFS image ${i + 1}: the files read back`,
          read.id == 'DragonFS 2.1' && holds(read.chain) && holds(read.table) && read.inOrder);
    check(`DragonFS image ${i + 1}: crc32 ${hex(crc)}`, Converter.crc32(image) == crc, hex(Converter.crc32(image)));
  });
}

// An engine ROM of made-up bytes: a table of contents at 0x1010 with one file that ends at `end`
function fakeEngine(size, end) {
  const rom = pattern(size), view = new DataView(rom.buffer);
  view.setUint32(0, 0x80371240);
  rom.set(ascii('TOC0'), 0x1010);
  view.setUint32(0x1018, 16 + 32);
  view.setUint16(0x101c, 32);
  view.setUint16(0x101e, 1);
  view.setUint32(0x1020, 0x2000);
  view.setUint32(0x1024, end - 0x2000);
  return rom;
}

async function checkPayload() {
  const engine = fakeEngine(0x23456, 0x15000), blob = pattern(1001);
  const out = Converter.appendPayload(engine, blob, 'kind', 3), view = new DataView(out.buffer);
  const place = 0x30000, u32 = at => view.getUint32(place + at);
  check('payload: the engine comes first, then zeros to 64 KB', same(out.subarray(0, engine.length), engine) &&
        out.subarray(engine.length, place).every(b => b == 0));
  check('payload: the header', same(out.subarray(place, place + 8), ascii('S64PAYLD')) && u32(8) == 1 &&
        u32(12) == 64 && u32(16) == blob.length && u32(20) == Converter.crc32(blob) &&
        same(out.subarray(place + 24, place + 48), Buffer.from('kind'.padEnd(24, '\0'))) && u32(48) == 3 &&
        u32(52) == Converter.crc32(out.subarray(place, place + 52)) && u32(56) == 0 && u32(60) == 0);
  check('payload: the data, then zeros to 512 bytes', same(out.subarray(place + 64, place + 64 + 1001), blob) &&
        out.length == place + 0x600 && out.subarray(place + 64 + 1001).every(b => b == 0));

  const cart = Converter.makeCartridge(engine, blob);
  const files = readDragonFs(cart.subarray(place + 64, place + 64 + new DataView(cart.buffer).getUint32(place + 16)));
  check('cartridge: the game data and its settings', same(files.chain['zelda3_assets.dat'], blob) &&
        Buffer.from(files.chain['payload.cfg']).toString() ==
        `mode=game\npath=new\nassets_crc=${hex(Converter.crc32(blob))}\nrenderer=s64\ndsp=rspv\n`);

  const make = rom => () => Converter.makeCartridge(rom, blob);
  await refused('refuses an engine that is no N64 ROM', make(pattern(0x20000)), 'not an engine ROM');
  await refused('refuses an empty engine file', make(new Uint8Array(0)), 'not an engine ROM');
  const noTable = fakeEngine(0x20000, 0x15000);
  noTable.fill(0, 0x1010, 0x1014);
  await refused('refuses an N64 ROM without a table of contents', make(noTable), 'not an engine ROM');
  await refused('refuses an engine that has game data', make(cart), 'already has game data');
  await refused('refuses an engine that is cut off', make(fakeEngine(0x10000, 0x50000)), 'damaged');
  await refused('refuses an engine with too much after it', make(fakeEngine(0x130000, 0x15000)), 'damaged');
}

// The assets of a game data file: {name: bytes}
function readAssets(file) {
  const view = new DataView(file.buffer, file.byteOffset, file.length), u32 = at => view.getUint32(at, true);
  const count = u32(80), names = 88 + count * 4, assets = {};
  let at = names + u32(84);
  Buffer.from(file.subarray(names, at)).toString().split('\0').slice(0, -1).forEach((name, i) => {
    at = at + 3 & ~3;
    assets[name] = file.subarray(at, at + u32(88 + i * 4));
    at += u32(88 + i * 4);
  });
  return {assets, count, end: at};
}

async function checkGame(romPath, enginePath) {
  const rom = await Converter.findRom(new Uint8Array(fs.readFileSync(romPath)), path.basename(romPath));
  check('finds the ROM', rom.length == ROM_SIZE);
  const headered = new Uint8Array(ROM_SIZE + 512);
  headered.set(rom, 512);
  const zipped = zip([{name: 'other.sfc', data: pattern(ROM_SIZE)}, {name: 'game.smc', data: headered}]);
  check('finds it with a copier header', same(await Converter.findRom(headered, 'game.smc'), rom));
  check('finds it in a zip, after another file of the same size', same(await Converter.findRom(zipped, 'g.zip'), rom));

  const before = Converter.crc32(rom), start = performance.now(), assets = Converter.makeAssets(rom);
  const time = Math.round(performance.now() - start), crc = Converter.crc32(assets), read = readAssets(assets);
  check(`game data: ${ASSETS_SIZE} bytes`, assets.length == ASSETS_SIZE, assets.length);
  check(`game data: crc32 ${hex(ASSETS_CRC)}`, crc == ASSETS_CRC, hex(crc));
  check(`game data: ${read.count} assets, up to the end of the file`,
        Object.keys(read.assets).length == read.count && read.end == assets.length);
  check('the ROM is left as it was', Converter.crc32(rom) == before);
  console.log(`     made in ${time} ms`);
  if (!enginePath) return;

  const engine = new Uint8Array(fs.readFileSync(enginePath)), cart = Converter.makeCartridge(engine, assets);
  check('cartridge: starts with the engine', same(cart.subarray(0, engine.length), engine));
  const built = enginePath.replace(/-engine(\.z64)$/i, '$1');
  if (built != enginePath && fs.existsSync(built)) {
    check(`cartridge: the same as ${path.basename(built)}`, same(cart, fs.readFileSync(built)));
  }
  console.log(`     ${cart.length} bytes, crc32 ${hex(Converter.crc32(cart))}`);
}

async function main() {
  const [romPath, enginePath] = process.argv.slice(2);
  checkScript();
  checkSums();
  await checkRefusals();
  checkDragonFs();
  await checkPayload();
  if (romPath) await checkGame(romPath, enginePath); else console.log('skip the game data: no ROM given');
  console.log(failures ? `${failures} failed` : 'all passed');
  process.exit(failures ? 1 : 0);
}

main().catch(e => {
  console.log(`FAIL ${e.stack}`);
  process.exit(1);
});
