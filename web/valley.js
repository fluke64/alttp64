// The world of the page's picture, in the manner of a Nintendo 64: a lake in a valley of some thousand triangles, textures of 32
// or 64 points drawn softly between three of them, light worked out at the corners, and fog. This file has the shapes, the
// textures and the programs for the graphics card; web/lights.js puts the picture together.
function Valley() {
  'use strict';
  const TAU = Math.PI * 2, clamp = v => Math.min(1, Math.max(0, v)), mix = (a, b, k) => a + (b - a) * k;
  const smooth = (from, to, v) => { v = clamp((v - from) / (to - from)); return v * v * (3 - 2 * v); };
  const random = seed => () => {
    seed = seed + 0x6d2b79f5 | 0;
    let t = Math.imul(seed ^ seed >>> 15, 1 | seed);
    t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t;
    return ((t ^ t >>> 14) >>> 0) / 4294967296;
  };
  // Smooth noise, 0 to 1, that starts over after `n` steps either way
  const noise = (seed, n) => {
    const r = random(seed), grid = Float32Array.from({length: n * n}, r), at = (x, y) => grid[((y % n) + n) % n * n + ((x % n) + n) % n];
    return (x, y) => {
      const X = Math.floor(x), Y = Math.floor(y), u = x - X, v = y - Y, s = u * u * (3 - 2 * u), t = v * v * (3 - 2 * v);
      return mix(mix(at(X, Y), at(X + 1, Y), s), mix(at(X, Y + 1), at(X + 1, Y + 1), s), t);
    };
  };
  const tile = (n, draw) => Uint8Array.from({length: n * n}, (_, i) => 255 * clamp(draw(i % n / n, Math.floor(i / n) / n)));

  // ---- textures, brightness only ----
  const n4 = noise(5, 4), n8 = noise(6, 8), n16 = noise(7, 16), n32 = noise(8, 32);
  const skins = [
    tile(32, (x, y) => .2 + .3 * n8(x * 8, y * 8) + .28 * n16(x * 16, y * 16) + .32 * n32(x * 32, y * 32)),                              // meadow
    tile(32, (x, y) => .06 + .42 * n4(x * 4, y * 4) + .36 * Math.abs(2 * n8(x * 8, y * 8) - 1) + .2 * n16(x * 16 + 5, y * 16) + .1 * n32(x * 32, y * 32)),       // rock
    tile(32, (x, y) => .1 + .5 * ((y * 4 + Math.abs(x * 8 % 2 - 1) * .5) % 1) + .4 * n16(x * 16, y * 16)),                                 // boughs
  ];
  const ripple = tile(64, (x, y) => {
    const u = x + .05 * Math.sin(TAU * (y * 2 + .1)), v = y + .05 * Math.sin(TAU * (x * 2 + .4));
    return (1 - Math.abs(2 * n8(u * 8, v * 8) - 1)) ** 2 * .6 + (1 - Math.abs(2 * n16(u * 16 + 3, v * 16) - 1)) ** 2 * .4;
  });

  // ---- shapes: corner after corner, [place 3, normal 3, color 3, texture x, y, which] ----
  const rgb = color => [1, 3, 5].map(i => parseInt(color.slice(i, i + 2), 16) / 255);
  const blend = (a, b, k) => a.map((v, i) => mix(v, b[i], k));
  const unit = v => { const l = Math.hypot(...v) || 1; return v.map(q => q / l); };
  const cross = (a, b, c) => {
    const u = b.map((v, i) => v - a[i]), v = c.map((q, i) => q - a[i]);
    return unit([u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]);
  };

  // Seen from the water: u is the direction (sideways per step away), t goes from the shore, 0, to the last ridge, 1.
  const field = noise(41, 64);
  const shoreAt = u => mix(84, 27, smooth(.08, 1, Math.abs(u))) * (.9 + .2 * field(u * 3 + 9, 2));
  const LIT = [[0, 2.65, 1.15, 1.75], [-1.45, .75, .75, .95], [1.45, .75, .75, .95]];      // its windows: across, up, how wide, how high
  const away = (u, t) => shoreAt(u) * (1 + 3.4 * t ** 1.5);
  const tall = (u, t) => {
    const z = away(u, t), a = Math.abs(u), peak = (x, y, f) => (1 - Math.abs(2 * field(x, y) - 1)) ** f;
    const near = (peak(u * 4.3 + 23.6, t * 2.4 + 5, 2.2) * .62 + peak(u * 9.7 + 40, t * 4.9 + 8, 1.6) * .38) * smooth(.18, .5, t) * smooth(1, .7, t);
    const far = (peak(u * 5.6 + 3, t * 1.7 + 31, 1.8) * .6 + peak(u * 13.1 + 11, t * 3 + 50, 1.3) * .4) * smooth(.55, .86, t);
    return .5 * smooth(0, .06, t) + z * .022 * field(u * 6 + 30, t * 6 + 3) * smooth(.03, .3, t)
      + z * ((.02 + .19 * smooth(.1, .9, a)) * near + (.1 + .2 * smooth(.05, .8, a)) * far);
  };

  // The hut on a low rise among the pines: x, z, the height it stands at, how large it is; and its own directions
  const HUT = (u => { const z = away(u, .085); return [u * z, -z, tall(u, .085) + .55, .92]; })(-.262), TURN = -.2;
  const around = (i, y, k) => [HUT[0] + (i * Math.cos(TURN) - k * Math.sin(TURN)) * HUT[3], HUT[2] + y * HUT[3], HUT[1] + (i * Math.sin(TURN) + k * Math.cos(TURN)) * HUT[3]];

  const GROVES = [
    // the middle: a low far wood on both sides of the opening
    [-.155, .1, 9, .035, 3.5, 5], [-.085, .13, 10, .035, 3.2, 6], [.095, .14, 8, .03, 3.1, 6], [.155, .1, 11, .035, 3.5, 8], [.215, .05, 3, .012, 3, 0],
    // to the right
    [.275, .06, 9, .035, 4.1, 9], [.335, .025, 1, 0, 3.1, 0], [.42, .055, 12, .042, 4.7, 11], [.505, .028, 2, .012, 3.2, 0], [.6, .05, 12, .05, 5.1, 12],
    [.72, .025, 3, .025, 3.6, 0], [.86, .05, 14, .075, 5.2, 12], [1.06, .045, 12, .08, 5, 10], [1.3, .05, 12, .1, 5, 10], [1.6, .05, 12, .13, 5, 8],
    // to the left, past the hut
    [-.4, .03, 1, 0, 3.3, 0], [-.475, .06, 11, .038, 4.8, 9], [-.545, .022, 2, .012, 3.3, 0], [-.645, .05, 11, .045, 5.1, 12], [-.725, .03, 1, 0, 3.7, 0],
    [-.83, .05, 14, .07, 5.3, 12], [-1.02, .045, 12, .08, 5, 10], [-1.26, .05, 12, .1, 5, 10], [-1.56, .05, 12, .13, 5, 8],
  ];

  function ground(meadow, rock, snow, bough) {
    const out = [], r = random(11), C = 78, R = 13, points = [];
    const put = (p, n, c, x, y, skin) => out.push(p[0], p[1], p[2], n[0], n[1], n[2], c[0], c[1], c[2], x, y, skin);
    for (let j = 0; j <= R; j++) for (let i = 0; i <= C; i++) {
      const u = (i / C * 2 - 1) * 2 + (r() - .5) * .026, t = clamp((j + (j && j < R ? (r() - .5) * .7 : 0)) / R), z = away(u, t), y = j ? tall(u, t) : -.6;
      const white = smooth(.085, .16, y / z + (r() - .5) * .07), hard = smooth(.16, .36, t);
      points.push({p: [u * z, y, -z], c: blend(blend(meadow, rock, hard), snow, white), t});
    }
    const at = (i, j) => points[j * (C + 1) + i];
    for (const q of points) q.n = [0, 0, 0];
    const faces = [];
    for (let j = 0; j < R; j++) for (let i = 0; i < C; i++) {
      const a = at(i, j), b = at(i + 1, j), c = at(i, j + 1), d = at(i + 1, j + 1);
      for (const face of (i + j) % 2 ? [[a, b, c], [b, d, c]] : [[a, b, d], [a, d, c]]) {
        let n = cross(face[0].p, face[1].p, face[2].p);
        if (n[1] < 0) n = n.map(v => -v);
        for (const q of face) q.n = q.n.map((v, k) => v + n[k]);
        faces.push([face, n]);
      }
    }
    for (const [face, n] of faces) {
      const skin = face[0].t < .2 ? 0 : 1, size = skin ? .05 : .11;
      const [X, Y, Z] = n.map(Math.abs), lay = Y > .8 ? p => [p[0], p[2]] : X > Z ? p => [p[2] * .8 + p[1] * .3, p[1]] : p => [p[0] + p[1] * .3, p[1]];
      for (const q of face) put(q.p, unit(blend(unit(q.n), n, .6)), q.c, ...lay(q.p).map(v => v * size), skin);
    }
    // Pines: three or four hats of five or six sides on a stem
    const cone = (x, y, z, wide, high, sides, turn, low, top) => {
      const ring = k => { const a = turn + k / sides * TAU; return [x + Math.cos(a) * wide, y, z + Math.sin(a) * wide]; }, tip = [x, y + high, z];
      for (let k = 0; k < sides; k++) {
        const a = ring(k), b = ring(k + 1), side = p => unit([p[0] - x, wide * .55, p[2] - z]), m = unit([(a[0] + b[0]) / 2 - x, wide * .55, (a[2] + b[2]) / 2 - z]);
        put(a, unit(blend(side(a), m, .5)), low, k * .5, 0, 2);
        put(b, unit(blend(side(b), m, .5)), low, k * .5 + .5, 0, 2);
        put(tip, m, top, k * .5 + .25, 1, 2);
      }
    };
    const pine = (u, t, size, wood) => {
      const z = away(u, t), x = u * z, y = tall(u, t) - .25;
      if (t < .01 || Math.hypot(x - HUT[0], -z - HUT[1]) < 3.4 || Math.abs(x - HUT[0]) < 2.6 && -z > HUT[1]) return;      // room for the hut, and for its light
      const n = size > 3.6 ? 4 : 3, wide = size * (.17 + .05 * wood()), turn = wood() * TAU, sides = 5 + (wood() > .5);
      const shade = .8 + .4 * wood(), low = bough.map(v => v * .38 * shade), top = bough.map((v, i) => v * shade * (i === 1 ? 1.05 : 1));
      cone(x, y, -z, size * .045, size * .5, 4, turn, [.08, .07, .1], [.08, .07, .1]);
      for (let i = 0; i < n; i++) {
        const q = i / n;
        cone(x, y + size * (.13 + q * .7), -z, wide * (1.05 - q * .72), size * (.5 - q * .2), sides, turn + i * .7, low, top);
      }
    };
    // They stand in groves, tall inside and small at the rim, with clearings and a few lone ones between; from some of the
    // groves the wood climbs the slope behind, thinner the higher. In the middle, below the moon, the valley is open.
    // [where, how far from the shore, how many, how wide a grove, how tall, how many climb]
    for (const [k, [u, t, many, wide, high, climb]] of GROVES.entries()) {
      const wood = random(300 + k);
      for (let i = 0; i < many; i++) {
        const a = i * 2.4 + wood(), d = many > 1 ? Math.sqrt((i + .3) / many) : 0;      // spread like the seeds of a sunflower: none on top of another
        pine(u + Math.cos(a) * d * wide, t + Math.sin(a) * d * .035, high * (1.22 - .72 * d * d) * (.84 + .32 * wood()), wood);
      }
      for (let i = 0; i < climb; i++) {
        const up = ((i + wood()) / climb) ** 1.5;
        pine(u + (wood() - .5) * wide * (2.6 - 1.5 * up) + Math.sign(u) * up * .06, t + .045 + up * .22, high * (.8 + .4 * wood()), wood);
      }
    }
    // The hut by the lake: a roof down to the ground, a stone chimney, and light in its windows, the tall one a triangle
    {
      const sheet = (a, b, c, d, n, low, high = low, skin = 1) => {
        for (const [q, tone, i, j] of [[a, low, 0, 0], [b, low, 1, 0], [c, high, 0, 1], [b, low, 1, 0], [d, high, 1, 1], [c, high, 0, 1]]) put(q, n, tone, i * .5, j * .5, skin);
      };
      const way = (i, k, up = .15) => { const q = around(i, 0, k), o = around(0, 0, 0); return unit([q[0] - o[0], up, q[2] - o[2]]); }, front = way(0, 1);
      const box = (x0, x1, y0, y1, z0, z1, low, high = low) => {
        sheet(around(x0, y0, z1), around(x1, y0, z1), around(x0, y1, z1), around(x1, y1, z1), front, low, high);
        for (const [x, s] of [[x0, -1], [x1, 1]]) sheet(around(x, y0, z1), around(x, y0, z0), around(x, y1, z1), around(x, y1, z0), way(s, 0), low, high);
        sheet(around(x0, y1, z1), around(x1, y1, z1), around(x0, y1, z0), around(x1, y1, z0), [0, 1, 0], high);
      };
      // On its front: a panel, and a triangle; `lit` ones shine by themselves
      const lit = 3, flat = (x0, x1, y0, y1, z, low, high = low) => sheet(around(x0, y0, z), around(x1, y0, z), around(x0, y1, z), around(x1, y1, z), front, low, high, lit);
      const three = (half, y0, y1, z, low, high, skin) => [[-half, y0, low], [half, y0, low], [0, y1, high]].forEach(([x, y, tone], i) => put(around(x, y, z), front, tone, i * .25, i >> 1, skin));
      const wood = [.2, .16, .22], plank = [.32, .25, .3], slate = [.2, .22, .36], edge = [.38, .4, .58], stone = [.3, .31, .42], pale = [.46, .47, .6], warmth = [1, .66, .24];
      // Pines about it
      for (const [i, k, size] of [[-4.6, .8, 5.6], [-6.4, -1.8, 6.6], [-3.9, -3.4, 7.2], [4.9, -.6, 6.2], [6.8, 1.4, 4.9], [3.8, -3.8, 7.4], [.4, -4.6, 6.6], [8.6, -1.6, 5.4], [-8.8, .6, 4.6]]) {
        const [x, , z] = around(i, 0, k), y = HUT[2] - 1.4, high = size * .78, low = bough.map(v => v * .36), top = bough.map(v => v * .95);
        for (let q = 0; q < 4; q++) cone(x, y + high * (.1 + q * .19), z, high * (.21 - q * .036), high * (.46 - q * .05), 6, q + i, low, top);
      }
      // It stands on a low knoll: grass up to the doorstep, and down on all sides into the meadow
      const knoll = [[0, 0, .08], [3.7, 3.1, .02], [7.2, 5.6, -.5], [13, 9, -2.2]], turf = (i, k) => {
        const [x, z, y] = knoll[i], a = k / 12 * TAU, bump = i ? 1 + .13 * Math.sin(k * 2.7 + i * 1.9) : 1; return around(Math.cos(a) * x * bump, y, Math.sin(a) * z * bump + .2);
      };
      for (let i = 0; i < 3; i++) for (let k = 0; k < 12; k++) for (const f of [[turf(i, k), turf(i + 1, k), turf(i + 1, k + 1)], ...(i ? [[turf(i, k), turf(i + 1, k + 1), turf(i, k + 1)]] : [])]) {
        let m = cross(...f);
        if (m[1] < 0) m = m.map(v => -v);
        for (const q of f) put(q, unit(blend(m, [0, 1, 0], .65)), meadow, q[0] * .11, q[2] * .11, 0);
      }
      box(-2.7, 2.7, -.4, 0, -1.9, 2.3, wood, plank);
      three(2.75, 0, 5.7, 1.7, plank, [.42, .33, .36], 1);
      for (const s of [-1, 1]) {                 // the roof, and its pale edge toward us
        sheet(around(s * 3.25, -.35, 2.15), around(s * 3.25, -.35, -2.2), around(0, 6.25, 2.15), around(0, 6.25, -2.2), way(s, .15, .55), slate, edge, 2);
        sheet(around(s * 3.25, -.35, 2.17), around(s * 2.95, -.35, 2.17), around(0, 6.25, 2.17), around(0, 5.75, 2.17), front, pale);
      }
      three(.72, 2.65, 4.75, 1.76, warmth, warmth, lit);
      flat(-.05, .05, 2.65, 4.5, 1.8, wood);
      flat(-.62, .62, 3.25, 3.35, 1.8, wood);
      for (const x of [-1.45, 1.45]) {
        flat(x - .38, x + .38, .75, 1.7, 1.76, warmth);
        flat(x - .05, x + .05, .75, 1.7, 1.8, wood);
        flat(x - .38, x + .38, 1.18, 1.28, 1.8, wood);
      }
      flat(-.55, .55, 0, 1.98, 1.74, [.34, .24, .19], [.5, .36, .24]);      // the door: frame, boards, handle
      flat(-.42, .42, 0, 1.85, 1.78, [.17, .085, .06], [.33, .165, .09]);
      flat(.22, .32, .84, .98, 1.8, [.9, .66, .3]);
      box(1.65, 2.45, .5, 6.1, -.9, -.1, stone, pale);
      box(1.55, 2.55, 6.1, 6.35, -1, 0, pale);
    }
    // A range of mountains: its foot and its crest from one end to the other, with ribs and gullies between
    const range = (from, to, foot, crest, seed, shape) => {
      const r = random(shape), step = 5.6, n = Math.round((to - from) / step), grid = [], rows = [[0, 0], [.32, 5], [.62, 10.5], [.86, 15.5], [1, 21], [.5, 38]];
      for (let i = 0; i <= n; i++) {
        const plain = from + (to - from) * i / n, x = plain + (r() - .5) * step * .75;
        // No two ribs alike, nor at one distance: broad swells with something smaller on them
        const rib = clamp(field(x * .045 + 12, seed) * 1.5 - .25) * 1.5 - .75 + (r() - .5) * .5, high = crest(x) * (1 + rib * .16);
        const front = foot(x) + rib * 2.6;
        grid.push(rows.map(([up, back], k) => {
          return {p: [x + (k ? (r() - .5) * 2.4 : 0), k ? high * up * (1 + (r() - .5) * .12) : -1, front - back + (k ? rib * 1.2 : 0)], n: [0, 0, 0],
                  c: blend(blend(meadow, rock, clamp(up * 2.1)), snow, smooth(.7, 1, up) * smooth(12, 20, high) * .85)};
        }));
      }
      const faces = [];
      for (let i = 0; i < n; i++) for (let k = 0; k + 1 < rows.length; k++) {
        const [a, b, c, d] = [grid[i][k], grid[i + 1][k], grid[i][k + 1], grid[i + 1][k + 1]];
        for (const f of (i + k) % 2 ? [[a, b, c], [b, d, c]] : [[a, b, d], [a, d, c]]) {
          let m = cross(f[0].p, f[1].p, f[2].p);
          if (m[1] < 0) m = m.map(v => -v);
          for (const q of f) q.n = q.n.map((v, q2) => v + m[q2]);
          faces.push([f, m]);
        }
      }
      for (const [f, m] of faces) {
        const [X, Y, Z] = m.map(Math.abs), lay = Y > .8 ? q => [q[0], q[2]] : X > Z ? q => [q[2] * .8 + q[1] * .3, q[1]] : q => [q[0] + q[1] * .3, q[1]];
        for (const q of f) put(q.p, unit(blend(unit(q.n), m, .6)), q.c, ...lay(q.p).map(v => v * .05), 1);
      }
      // Woods on its lower slopes: in groves, broad at the foot, narrow and thin where they end above
      const wood = random(seed);
      for (let k = 0, place = wood(); place < n - 1; k++, place += 1.1 + 1.9 * wood()) {
        const many = 7 + wood() * 9 | 0, top = .7 + 1.5 * wood(), wide = .4 + .5 * wood(), lean = (wood() - .5) * .9;
        for (let m = 0; m < many; m++) {
          const up = ((m + wood()) / many) ** 1.4, a = clamp((place + lean * up + (wood() - .5) * 2 * wide * (1 - .75 * up)) / (n - .01)) * (n - .01), b = up * top;
          const i = Math.min(a | 0, n - 1), j = b | 0, u = a - i, v = b - j, [p0, p1, p2, p3] = [grid[i][j], grid[i + 1][j], grid[i][j + 1], grid[i + 1][j + 1]].map(q => q.p);
          const at = [0, 1, 2].map(q => mix(mix(p0[q], p1[q], u), mix(p2[q], p3[q], u), v));
          const size = (2.3 + 1.6 * wood()) * (1.1 - .35 * up), tone = .8 + .4 * wood(), low = bough.map(v => v * .38 * tone), high = bough.map(v => v * tone);
          for (let q = 0; q < 3; q++) cone(at[0], at[1] - .4 + size * (.1 + q * .23), at[2] + .4, size * (.2 - q * .045), size * (.48 - q * .05), 5, m + q, low, high);
        }
      }
    };
    // On the left one long spur, from the mountain behind the hut down to the shore; on the right a shoulder of the high
    // mountains there
    const through = marks => x => { let i = 1; while (i < marks.length - 1 && x > marks[i][0]) i++; const [x0, y0] = marks[i - 1], [x1, y1] = marks[i]; return mix(y0, y1, smooth(0, 1, (x - x0) / (x1 - x0)) * .5 + clamp((x - x0) / (x1 - x0)) * .5); };
    range(-96, 27, through([[-96, -176], [-46, -164], [-25, -131], [-8, -128], [10, -124], [27, -119]]), through([[-96, 14], [-66, 25], [-44, 27], [-31, 21.5], [-20, 17], [-10, 11.5], [2, 7], [14, 3.6], [27, .6]]), 30, -147608513);
    range(11, 122, x => -138 + 9 * smooth(16, 32, x) + 26 * smooth(48, 112, x), x => 1.5 + 12.5 * smooth(12, 38, x) + 15 * smooth(42, 74, x) + 6 * smooth(78, 112, x), 33, 1288488315);
    return new Float32Array(out);
  }

  // A ball of 320 triangles
  function ball() {
    const g = (1 + Math.sqrt(5)) / 2, out = [];
    const v = [[-1, g, 0], [1, g, 0], [-1, -g, 0], [1, -g, 0], [0, -1, g], [0, 1, g], [0, -1, -g], [0, 1, -g], [g, 0, -1], [g, 0, 1], [-g, 0, -1], [-g, 0, 1]].map(unit);
    let faces = [[0, 11, 5], [0, 5, 1], [0, 1, 7], [0, 7, 10], [0, 10, 11], [1, 5, 9], [5, 11, 4], [11, 10, 2], [10, 7, 6], [7, 1, 8],
                 [3, 9, 4], [3, 4, 2], [3, 2, 6], [3, 6, 8], [3, 8, 9], [4, 9, 5], [2, 4, 11], [6, 2, 10], [8, 6, 7], [9, 8, 1]].map(f => f.map(i => v[i]));
    for (let k = 0; k < 2; k++) faces = faces.flatMap(([a, b, c]) => {
      const [d, e, f] = [[a, b], [b, c], [c, a]].map(([p, q]) => unit(p.map((s, i) => s + q[i])));
      return [[a, d, f], [d, b, e], [f, e, c], [d, e, f]];
    });
    for (const f of faces) {
      const n = unit(f[0].map((_, i) => f[0][i] + f[1][i] + f[2][i]));
      for (const p of f) out.push(...p, ...unit(blend(p, n, .8)), 1, 1, 1, 0, 0, 0);
    }
    return new Float32Array(out);
  }

  // ---- programs ----
  // A texture as that machine drew it: between three of its points, not four
  const SOFT = `
    float soft(sampler2D t, vec2 at) {
      vec2 n = vec2(textureSize(t, 0)), o = fract(at * n - .5);
      o -= step(1., o.x + o.y);
      float a = texture(t, at - o / n).r;
      return a + abs(o.x) * (texture(t, at - vec2(o.x - sign(o.x), o.y) / n).r - a) + abs(o.y) * (texture(t, at - vec2(o.x, o.y - sign(o.y)) / n).r - a);
    }`;
  // The color of the air in the direction of a pixel. Everything far away fades into it, and the sky starts with it.
  const HAZE = `
    uniform vec2 size, lamp;         // of the picture, in pixels; where the large light is, from its lower left
    uniform float foot, unit, power; // the row of the horizon; the page's height in pixels; how bright the large light is
    uniform vec3 fog, gold, cool;    // its color while it is made, and as the moon
    uniform float front;             // how far the moon's light has come, in heights of the page
    vec3 lightAt(vec2 at) { return mix(gold, cool, smoothstep(0., .5, front - length((at - lamp) / unit))); }
    vec3 haze(vec2 at) {
      vec3 silver = lightAt(at);
      vec2 d = (at - lamp) / unit;
      return fog * mix(1., .7, smoothstep(0., .4, (at.y - foot) / unit)) * (1. - .12 * power) + silver * power * .3 * exp(-length(d * vec2(.75, 1.15)) * 4.2);
    }`;
  const HEAD = '#version 300 es\n    precision highp float;';

  const SKY = `${HEAD}${HAZE}
    uniform vec3 middle, top;
    out vec4 color;
    void main() {
      vec2 at = gl_FragCoord.xy;
      float up = (at.y - foot) / unit;
      vec3 silver = lightAt(at), c = mix(haze(at), middle * (1. - .1 * power), smoothstep(.0, .36, up));
      c = mix(c, top, smoothstep(.26, .8, up));
      color = vec4(c + silver * power * .17 * exp(-length((at - lamp) / unit) * 5.5), 1);
    }`;

  // Clouds: a high, broken layer whose rows run away from us to the foot of the moon, thin enough for its light to come
  // through. Brightest at their edges and near it, and gone in the haze low down.
  const CLOUDS = `${HEAD}${HAZE}
    uniform float time;
    uniform vec3 dim, warm;
    out vec4 color;
    float hash(vec2 p) { p = fract(p * vec2(.1031, .1137)); p += dot(p, p.yx + 33.33); return fract((p.x + p.y) * p.x * 7.13 + p.y * 3.7); }
    float noise(vec2 p) {
      vec2 i = floor(p), f = fract(p);
      f = f * f * f * (f * (f * 6. - 15.) + 10.);
      return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + 1.), f.x), f.y);
    }
    float cloud(vec2 p, int steps) {
      float v = 0., much = .5;
      for (int i = 0; i < steps; i++) { v += much * noise(p); p = mat2(1.62, 1.18, -1.18, 1.62) * p + 5.3; much *= .5; }
      return v;
    }
    float puffs(vec2 p) {            // round lumps, with smaller ones on them
      float v = 0., much = .62;
      for (int i = 0; i < 3; i++) {
        vec2 cell = floor(p), f = p - cell;
        float near = 1.;
        for (int j = 0; j < 9; j++) {
          vec2 o = vec2(j % 3 - 1, j / 3 - 1), at = o + .5 + .42 * (vec2(hash(cell + o), hash(cell + o + 57.)) * 2. - 1.) - f;
          near = min(near, dot(at, at));
        }
        v += much * (1. - near);
        p = mat2(1.9, 1.1, -1.1, 1.9) * p + 3.7;
        much *= .45;
      }
      return v;
    }
    vec2 moon;
    float layer(vec2 s) {            // how thick the cloud is there
      float far = 1. / (s.y + .2);
      vec2 p = vec2(s.x * far * 1.05, far * 1.9 + time * .02);
      float rows = noise(p * vec2(1.55, .33) + 3.) * .62 + noise(p * vec2(3.4, .8) + 11.) * .38;
      float open = .34 * exp(-dot(s - moon, s - moon) * 19.) + .1 * smoothstep(.75, 1.1, s.y);     // less of it at the light
      float v = (rows - .5) * 1.35 + (puffs(p * vec2(2.5, 2.)) - .7) * .85 + (cloud(p * 9., 3) - .44) * .34 - open;
      return clamp(v * 2.9, 0., 1.);
    }
    void main() {
      vec2 s = (gl_FragCoord.xy - vec2(size.x * .5, 0)) / size.y;
      moon = vec2(0, lamp.y / size.y);
      vec2 way = moon - s;
      float away = length(way), fall = exp(-length(way * vec2(.62, 1.)) * 2.6), close = exp(-away * away * 14.), d = layer(s);
      color = vec4(0);
      if (d < .003) return;
      float edge = clamp((d - layer(s + way / (away + .001) * .024)) * 1.5, 0., 1.), thin = exp(-d * 2.1);
      vec3 silver = lightAt(gl_FragCoord.xy), c = dim * (.66 + .34 * edge) + power * (silver * fall * (.1 + .6 * thin + .95 * edge) + warm * close * (.05 + .3 * thin + .12 * edge));
      color = vec4(min(c, 1.), 1) * smoothstep(0., .5, d) * (.62 + .3 * d) * smoothstep(.0, .2, s.y);
    }`;

  const LAND_AT = `#version 300 es
    layout(location = 0) in vec3 place;
    layout(location = 1) in vec3 normal;
    layout(location = 2) in vec3 tone;
    layout(location = 3) in vec3 skin;
    uniform vec2 size;
    uniform float foot, focal, power;
    uniform vec3 dim, gold, cool;
    uniform vec2 lamp;
    uniform float unit, front;
    out vec3 shade, raw, at;
    out float mist;
    void main() {
      vec3 p = place - vec3(0, .95, 0);
      float z = -p.z;
      gl_Position = vec4(2. * focal * p.x / size.x, 2. * (foot * z + focal * p.y) / size.y - z, z * 1.004 - 2.004, z);
      // Light from the moon, which stands behind it all: it runs along the tops and the sides that face the middle.
      vec3 n = normalize(normal), l = normalize(vec3(-place.x * .9, 95. - place.y, -120. - place.z * .5));
      float lit = max(dot(n, l) * .62 + .38, 0.), up = n.y * .5 + .5;
      raw = tone;
      vec3 silver = mix(gold, cool, smoothstep(0., .5, front - length(((gl_Position.xy / max(gl_Position.w, .01) * .5 + .5) * size - lamp) / unit)));
      shade = tone * (dim * (.34 + .66 * up) + silver * power * lit * lit * .85);
      at = skin;
      float far = pow(smoothstep(18., 290., z), .72) * .95, low = exp(-max(place.y, 0.) / (.7 + z * .042)) * smoothstep(14., 90., z);
      mist = 1. - (1. - far) * (1. - low * .9);
    }`;
  const LAND = `${HEAD}
    precision highp sampler2DArray;${HAZE}
    uniform sampler2DArray skins;
    uniform vec4 flies[16];           // the fireflies near it: where, how far they shine, how brightly
    uniform vec3 hues[16];
    in vec3 shade, raw, at;
    in float mist;
    out vec4 color;
    void main() {
      vec2 o = fract(at.xy * 32. - .5);
      o -= step(1., o.x + o.y);
      float kind = floor(at.z + .5), k = min(kind, 2.), a = texture(skins, vec3(at.xy - o / 32., k)).r;
      float t = a + abs(o.x) * (texture(skins, vec3(at.xy - vec2(o.x - sign(o.x), o.y) / 32., k)).r - a)
                  + abs(o.y) * (texture(skins, vec3(at.xy - vec2(o.x, o.y - sign(o.y)) / 32., k)).r - a);
      t = .42 + 1.12 * t;
      vec3 c = shade * t;
      for (int i = 0; i < 16; i++) {
        vec2 d = (gl_FragCoord.xy - flies[i].xy) / flies[i].z;
        c += (raw * 1.3 + .04) * hues[i] * flies[i].w * t * exp(-dot(d, d));
      }
      bool window = kind > 2.5;
      if (window) c = raw * 1.15;
      color = vec4(mix(c, haze(gl_FragCoord.xy), window ? mist * .28 : mist), 1);
    }`;

  const MOON_AT = `#version 300 es
    layout(location = 0) in vec3 place;
    layout(location = 1) in vec3 normal;
    uniform float turn;
    out vec3 own;
    out float lit;
    void main() {
      float c = cos(turn), s = sin(turn), a = .28;
      mat3 m = mat3(1, 0, 0, 0, cos(a), sin(a), 0, -sin(a), cos(a)) * mat3(c, 0, -s, 0, 1, 0, s, 0, c);
      vec3 p = m * place, n = m * normal;
      own = place;
      lit = .82 + .28 * dot(n, normalize(vec3(-.45, .6, .66)));
      gl_Position = vec4(p.xy / 1.04, -p.z * .5, 1);
    }`;
  const MOON = `${HEAD}
    uniform sampler2D face;
    in vec3 own;
    in float lit;
    out vec4 color;
    void main() {
      vec2 n = vec2(textureSize(face, 0)), at = own.xy * vec2(own.z < 0. ? -.5 : .5, -.5) * .97 + .5, o = fract(at * n - .5);
      o -= step(1., o.x + o.y);
      vec3 a = texture(face, at - o / n).rgb;
      a += abs(o.x) * (texture(face, at - vec2(o.x - sign(o.x), o.y) / n).rgb - a) + abs(o.y) * (texture(face, at - vec2(o.x, o.y - sign(o.y)) / n).rgb - a);
      color = vec4(min(a * mix(vec3(.6, .74, 1.02), vec3(1.03), smoothstep(.62, 1.06, lit)), 1.), 1);
    }`;

  const WATER = `${HEAD}${SOFT}
    uniform sampler2D above, lights, ripple;
    uniform vec2 size;
    uniform float high, scale, time, lamp, wide;
    uniform vec3 deep, haze, tint, gold, cool;
    uniform vec3 moon;               // how far above the water it is, the page's height, how far its light has come
    out vec4 color;
    void main() {
      float x = gl_FragCoord.x, y = size.y - gl_FragCoord.y, near = y / size.y, far = 1. / (near * .93 + .07);
      vec2 at = vec2((x - size.x * .5) / size.y * far, far * 1.15);
      float a = soft(ripple, at * vec2(.15, .52) + time * vec2(.006, .021)), b = soft(ripple, at * vec2(.23, .77) + time * vec2(-.008, .015) + .37);
      float wave = (a + b - .62) * smoothstep(-.05, .3, near), side = (a - b) * (5. + 26. * near) * scale;
      vec3 seen = vec3(0), glints = vec3(0);
      for (int i = 0; i < 5; i++) {
        float k = float(i) - 2., up = y * 1.36 + wave * (9. + 62. * near) * scale + k * (.5 + 2. * near) * scale;
        seen += texture(above, vec2((x + side) / size.x, 1. - clamp(abs(up), 1., high - 1.) / high)).rgb / 5.;
        up += k * (2. + 9. * near) * scale;
        glints += texture(lights, vec2((x + side) / size.x, 1. - clamp(abs(up), 1., high - 1.) / high)).rgb / 5.;
      }
      vec3 c = mix(deep, seen * tint * 1.1, .93 - .2 * near);
      float net = smoothstep(.34, .72, a * .62 + b * .5);
      c += tint * haze * net * (.05 + .16 * near);
      float off = (x - size.x * .5 + side) / (wide * (.6 + 1.2 * near)), path = exp(-off * off * 1.5);
      vec3 shine = mix(gold, cool, smoothstep(0., .5, moon.z - length(vec2(x - size.x * .5, y + moon.x)) / moon.y));
      c += shine * lamp * path * (.1 + .85 * smoothstep(.3, .75, a * .6 + b * .55)) * (.95 - .72 * near);
      // Warm light, from the windows, breaks into glints on the ripples
      float amber = clamp((glints.r - glints.b) * 2.6 - glints.g * .6, 0., 1.), crest = smoothstep(.3, .66, a * .55 + b * .6);
      c += glints * (.12 + .5 * smoothstep(0., .4, near)) * mix(1., .22 + 2. * crest, amber);
      color = vec4(mix(c, haze, .62 * exp(-near * 8.)) * (1. - .5 * smoothstep(.55, 1., near)), 1);
    }`;

  // The last step: 32 steps a color, with a fine pattern where it falls between two of them
  const SCREEN = `${HEAD}
    uniform sampler2D picture;
    uniform vec2 size;
    out vec4 color;
    void main() {
      ivec2 at = ivec2(gl_FragCoord.xy), q = at & 3;
      int x = q.x ^ q.y, k = (x & 1) << 3 | (q.y & 1) << 2 | (x & 2) | (q.y & 2) >> 1;
      vec3 c = texture(picture, vec2(gl_FragCoord.x / size.x, 1. - gl_FragCoord.y / size.y)).rgb;
      float grey = dot(c, vec3(.3, .55, .15));
      c = mix(vec3(grey), c, 1.12);
      color = vec4(floor(clamp(c, 0., 1.) * 31. + (float(k) + .5) / 16.) / 31., 1);
    }`;

  return {ground, ball, chimney: around(2.05, 6.2, -.5), panes: LIT.map(([x, y, wide, high]) => [...around(x, y + high / 2, 1.6), wide * high]), skins, ripple, rgb, SKY, CLOUDS, LAND_AT, LAND, MOON_AT, MOON, WATER, SCREEN};
}
