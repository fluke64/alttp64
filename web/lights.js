// The page's picture: fireflies over a lake in a valley at night (web/valley.js), drawn small and in few colors, as a Nintendo
// 64 would have. They come closer while a file is held over the page, and gather in the middle into one large light while the
// new file is made. That light becomes the moon. It knows nothing of the project it is used for.
//
//   lights = Lights(canvas, colors)
//   colors = {top, middle, low, fog, dim, deep, moon, halo: '#rrggbb', land: four of them, lights: five}
//            the sky from its top down, the mist, light without the moon, deep water, the moon and its glow; meadow, rock, snow,
//            boughs; the fireflies
//   lights.call(on)                              a file is over the page, or no longer
//   lights.point(x, y)                           where it is
//   lights.hover(on)                             the pointer is over the empty place: its ring lights up a little; or over the moon:
//                                                the clouds before it part, and it shines brighter
//   lights.enter()                               at the start: a firefly lights up in the middle, swings out and draws the ring; the
//                                                promise is kept when the words in it may come
//   lights.gather()                              the lights gather; the promise is kept when they are one
//   lights.scatter()                             the file was the wrong one
function Lights(canvas, colors) {
  'use strict';
  // g is what is drawn on; view, on the page, gets it in the end, in fewer colors.
  const world = Valley(), view = canvas.getContext('2d'), g = document.createElement('canvas').getContext('2d');
  const calm = matchMedia('(prefers-reduced-motion: reduce)').matches;
  const TAU = Math.PI * 2, GATHER = calm ? 1.2 : 4.6;      // seconds
  const clamp = v => Math.min(1, Math.max(0, v)), mix = (a, b, k) => a + (b - a) * k;
  const smooth = (from, to, v) => { v = clamp((v - from) / (to - from)); return v * v * (3 - 2 * v); };
  let w, h, scale, middle, big, shore, fog, moon, moonWork, pool, glows = [], lights = [], dust = [], stars = [];
  let state = 'idle', since = 0, now = 0, called = false, pull = 0, glow = 0, size = 0, speed = 0, target = 0, risen = 0, near = false, warm = 0, face = 0, pulse = 0, kept = null;
  const PIXEL = () => Math.max(1.5, Math.min(3, Math.round(innerHeight / 210) / 2));      // how many of the page's pixels one of the picture's is
  let hand = null, detail = 1, pace = 0, fly = null;

  const parts = color => [1, 3, 5].map(i => parseInt(color.slice(i, i + 2), 16));
  const rgba = (color, alpha) => `rgba(${parts(color)},${alpha})`;
  const blend = (a, b, k) => '#' + parts(a).map((v, i) => Math.round(mix(v, parts(b)[i], k)).toString(16).padStart(2, '0')).join('');

  // The same picture each time
  function random(seed) {
    return () => {
      seed = seed + 0x6d2b79f5 | 0;
      let t = Math.imul(seed ^ seed >>> 15, 1 | seed);
      t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t;
      return ((t ^ t >>> 14) >>> 0) / 4294967296;
    };
  }

  function layer(draw, wide = w, high = h) {
    const c = document.createElement('canvas');
    c.width = wide;
    c.height = high;
    draw(c.getContext('2d'));
    return c;
  }

  function shade(c, y0, y1, ...stops) {
    const s = c.createLinearGradient(0, y0, 0, y1);
    stops.forEach(([at, color]) => s.addColorStop(at, color));
    c.fillStyle = s;
    c.fillRect(0, Math.min(y0, y1), w, Math.abs(y1 - y0) + 1);
  }

  // Smooth noise over a plane, 0 to 1
  function noiseField(seed) {
    const grid = Float32Array.from({length: 128 * 128}, random(seed));
    return (x, y) => {
      const X = Math.floor(x), Y = Math.floor(y), u = x - X, v = y - Y, s = u * u * (3 - 2 * u), t = v * v * (3 - 2 * v);
      const i = X & 127, k = X + 1 & 127, row = (Y & 127) * 128, next = (Y + 1 & 127) * 128;
      const a = grid[row + i], b = grid[next + i], top = a + (grid[row + k] - a) * s, foot = b + (grid[next + k] - b) * s;
      return top + (foot - top) * t;
    };
  }

  function mistCloth() {
    const r = random(31), grid = Array.from({length: 8 * 24}, r), at = (x, y) => grid[(y % 8) * 24 + x % 24];
    const smooth = (x, y, n) => {
      const X = Math.floor(x), Y = Math.floor(y), u = x - X, v = y - Y, s = u * u * (3 - 2 * u), t = v * v * (3 - 2 * v);
      return mix(mix(at(X % n, Y), at((X + 1) % n, Y), s), mix(at(X % n, Y + 1), at((X + 1) % n, Y + 1), s), t);
    };
    return layer(c => {
      const im = c.createImageData(384, 96), [R, G, B] = parts(blend(colors.low, '#ffffff', .35));
      for (let y = 0; y < 96; y++) for (let x = 0; x < 384; x++) {
        const v = smooth(x / 64, y / 32, 6) * .6 + smooth(x / 32, y / 16 + 3, 12) * .28 + smooth(x / 16, y / 8 + 5, 24) * .12;
        const i = (y * 384 + x) * 4;
        im.data.set([R, G, B, 255 * clamp((v - .38) * 2.4) * Math.sin(y / 96 * Math.PI) ** 1.5], i);
      }
      c.putImageData(im, 0, 0);
    }, 384, 96);
  }

  // The moon as we know it: seas with ragged shores, old craters by the hundred, and a few young ones with bright rays
  // It takes a while to draw, so it is made a few rows at a time (moonWork), long before it is needed.
  function* moonFace(c) {
    const n = 600, r = random(77), noise = noiseField(78);
    const rough = (x, y) => noise(x, y) * .5 + noise(x * 2.1 + 7, y * 2.1) * .27 + noise(x * 4.3, y * 4.3 + 3) * .15 + noise(x * 9.1 + 5, y * 9.1) * .08 - .5;
    // Where the seas are: across, up, size, depth
    const seas = [[-.27, .47, .3, 1], [.24, .44, .19, 1], [.38, .16, .22, 1.05], [.755, .28, .1, 1], [.66, -.05, .15, .8], [.47, -.24, .11, .8],
                  [-.2, -.33, .2, .75], [-.56, -.4, .115, .95], [-.66, .2, .25, .85], [-.5, -.02, .2, .75], [-.3, -.1, .16, .8], [.05, .3, .12, .55],
                  [-.05, .8, .16, .4], [.18, .77, .12, .4]];
    const shape = new Float32Array(n * n);            // light and shadow of the craters
    for (let i = 0; i < 620; i++) {
      if (i % 30 === 29) yield;
      const a = r() * TAU, d = Math.sqrt(r()) * .985, x = Math.cos(a) * d, y = Math.sin(a) * d, size = .006 + .045 * r() ** 5;
      const flat = Math.sqrt(1 - d * d) * .92 + .08, inSea = seas.some(([sx, sy, q]) => Math.hypot(x - sx, y - sy) < q * .9);
      if (inSea && r() < .8) continue;
      const deep = (.02 + r() * .05) * (.4 + size * 16), reach = Math.ceil(size * 1.7 * n / 2);
      const cx = Math.round((x + 1) * n / 2), cy = Math.round((1 - y) * n / 2);
      for (let j = -reach; j <= reach; j++) for (let k = -reach; k <= reach; k++) {
        const px = cx + k, py = cy + j;
        if (px < 0 || py < 0 || px >= n || py >= n) continue;
        const u = k * 2 / n, v = -j * 2 / n, along = (u * x + v * y) / (d || 1), across = (v * x - u * y) / (d || 1);
        const q = Math.hypot(along / flat, across) / size;       // seen from the side near the edge
        if (q > 1.7) continue;
        const slope = q < 1 ? -q : (1.7 - q) / .7, toward = (-u * .75 + v * .66) / (Math.hypot(u, v) || 1);
        shape[py * n + px] += deep * (slope * toward * .8 + (q > 1 ? .22 * (1.7 - q) / .7 : -.12 * (1 - q)));
      }
    }
    const light = parts(colors.moon), dark = parts(blend(blend(colors.moon, colors.low, .5), '#59636f', .22)), air = parts(blend(colors.low, colors.halo, .38));
    const im = c.createImageData(n, n), flat = Float64Array.from(seas.flat()), young = [[-.11, -.69, .032, 1.2, .62], [-.33, .16, .03, .3, .38], [-.6, .13, .02, .2, .3], [.22, -.18, .012, .1, .3]];
    for (let j = 0; j < n; j++) {
      if (j % 8 === 7) yield;
      for (let i = 0; i < n; i++) {
        const x = (i + .5) / n * 2 - 1, y = 1 - (j + .5) / n * 2, d = Math.hypot(x, y);
        if (d > 1) continue;
        const up = Math.sqrt(1 - d * d), bulge = 1 + (1 - up) * .5, X = x * bulge * 3 + 20, Y = y * bulge * 3 + 20;
        const mx = x + rough(X, Y) * .2, my = y + rough(X + 17, Y + 9) * .2, fine = rough(X * 3, Y * 3), wide = rough(X * .7 + 31, Y * .7);
        let sea = 0;
        for (let q = 0; q < flat.length; q += 4) {
          const a = mx - flat[q], b = my - flat[q + 1], away = (a * a + b * b) / (flat[q + 2] * flat[q + 2]);
          if (away < 3) sea += flat[q + 3] * Math.exp(-(away ** 1.35));
        }
        sea = smooth(.22, .85, sea + fine * .22);
        let ray = 0;
        for (const [cx, cy, size, long, much] of young) {
          const q = Math.hypot(x - cx, y - cy), turn = Math.atan2(y - cy, x - cx);
          const beam = smooth(.35, .95, noise(turn * 7 + 40, 30) * .5 + noise(turn * 17 + 40, q * 3 + 9) * .5) * (.55 + noise(x * 16 + 20, y * 16 + 20) * .9);
          ray = Math.max(ray, much * (Math.exp(-q / long * 2.6) * beam + 1.1 * Math.exp(-((q / size / 1.7) ** 2))));
        }
        const k = clamp(.12 + sea * (.6 + wide * .6 + fine * .45) + fine * .34 + wide * .22 - ray * (.24 + sea * .2) - shape[j * n + i]);
        const rim = .93 + .07 * up, haze = .03 + .3 * smooth(.3, -1.05, y) + .12 * smooth(.8, 1, d);
        const at = (j * n + i) * 4;
        for (let q = 0; q < 3; q++) im.data[at + q] = mix(mix(light[q], dark[q], k * .95) * rim, air[q], haze);
        im.data[at + 3] = 255 * smooth(0, .05, 1 - d);
      }
    }
    c.putImageData(im, 0, 0);
  }

  function plant() {
    const before = scale, last = before && layer(c => c.drawImage(canvas, 0, 0), canvas.width, canvas.height);
    scale = detail / PIXEL();
    w = canvas.width = g.canvas.width = Math.max(64, Math.round(innerWidth * scale));
    h = canvas.height = g.canvas.height = Math.max(64, Math.round(innerHeight * scale));
    middle = {x: w / 2, y: h / 2};
    big = 112 * scale;
    if (before) {                               // what moves goes on where it was, and the lake still has a picture to mirror
      view.drawImage(last, 0, 0, w, h);
      const k = scale / before;
      for (const l of lights) { l.px *= k; l.py *= k; l.r *= k; l.tail = []; }
      for (const d of dust) { d.x *= k; d.y *= k; d.size *= k; }
      size *= k; speed *= k; target *= k;
    }
    shore = Math.round(Math.max(h * .77, h / 2 + 178 * scale));
    fog = mistCloth();
    sketches = null;
    const r = random(7);
    stars = Array.from({length: Math.round(170 * Math.max(.6, w / h))}, () => {
      const x = Math.floor(r() * w), y = Math.floor(r() ** 1.15 * shore * .82), big = r() ** 7;
      return {x, y, seen: (.16 + .7 * r() ** 2) * (1 - y / shore) ** .6, big, pace: .5 + r() * 1.8, at: r() * TAU, tint: r()};
    });
  }

  // A soft round light, drawn once for each color
  function kindle() {
    moon = layer(c => { moonWork = moonFace(c); }, 600, 600);
    glows = [...colors.lights, colors.halo].map(color => layer(x => {
      const s = x.createRadialGradient(64, 64, 0, 64, 64, 64);
      s.addColorStop(0, 'rgba(255,255,255,1)');
      s.addColorStop(.1, 'rgba(255,255,248,.95)');
      s.addColorStop(.2, rgba(color, .55));
      s.addColorStop(.45, rgba(color, .16));
      s.addColorStop(1, rgba(color, 0));
      x.fillStyle = s;
      x.fillRect(0, 0, 128, 128);
    }, 128, 128));
  }
  const shine = (color, x, y, r, alpha) => {
    g.globalAlpha = clamp(alpha);
    g.drawImage(glows[color], x - r, y - r, r * 2, r * 2);
  };

  function wake() {
    const r = random(23), n = Math.round(Math.min(46, Math.max(25, innerWidth * innerHeight / 21000)));
    lights = Array.from({length: n}, (_, i) => {
      // Most of them low, by the water and the trees, a few up high; around the middle, not in it. A very small window, or a minimized one of no size, has no such place: not forever, then.
      let x, y, tries = 0;
      do { x = r(); y = .14 + .79 * r() ** .34; } while (++tries < 60 && Math.hypot((x - .5) * innerWidth, (y * .77 - .5) * innerHeight) < 190);
      const near = r() ** 2 * smooth(.1, .75, y);                    // the high ones small, as if far away
      return {x, y, near, size: 9 + near * 26, color: i % 5, a: r() * TAU, b: r() * TAU, s: .16 + r() * .3,
              wide: 26 + r() * 60, late: r(), px: 0, py: 0, r: 0, gone: 0, born: 0, tail: []};
    });
  }

  // Where a light drifts to by itself
  function drift(l) {
    const t = now * (calm ? .3 : 1);
    const high = shore - 14 * scale;                                // they stay above the water
    return [l.x * w + (Math.sin(t * l.s + l.a) + Math.sin(t * l.s * 2.3 + l.b) * .4) * l.wide * scale,
            Math.min(high, l.y * high + (Math.cos(t * l.s * 1.3 + l.b) + Math.sin(t * l.s * 3.1 + l.a) * .3) * l.wide * .7 * scale)];
  }

  function step(dt) {
    now += dt;
    since += dt;
    pull += ((called ? 1 : 0) - pull) * Math.min(1, dt * 3.2);
    warm += ((near ? 1 : 0) - warm) * Math.min(1, dt * 5);
    const all = lights.reduce((sum, l) => sum + l.size, 0);
    let taken = 0;
    for (const [i, l] of lights.entries()) {
      let [x, y] = drift(l);
      if (pull > .01) {                       // a ring around the middle, leaning to the file
        const turn = now * .5 + i / lights.length * TAU, r = (165 + l.late * 90) * scale;
        const lean = hand && state !== 'gather' ? .16 : 0;
        const k = pull * (.55 + l.late * .4);
        x = mix(x, mix(middle.x + Math.cos(turn) * r, hand ? hand.x : 0, lean), k);
        y = mix(y, mix(middle.y + Math.sin(turn) * r * .92, hand ? hand.y : 0, lean), k);
      }
      if (state !== 'gather') {               // the words in the middle stay readable
        const d = Math.hypot(x - middle.x, y - middle.y) || 1, free = (158 + l.late * 26) * scale;
        if (d < free) {
          x = middle.x + (x - middle.x) / d * free;
          y = middle.y + (y - middle.y) / d * free;
        }
      }
      if (state === 'gather' && !l.gone) {
        if (!l.r) {
          l.r = Math.hypot(l.px - middle.x, l.py - middle.y);
          l.turn = Math.atan2(l.py - middle.y, l.px - middle.x);
        }
        const start = l.order * GATHER * .56, k = clamp((since - start) / (GATHER * .34)), wait = Math.min(since, start);
        const r = l.r * (1 - k * k * (3 - 2 * k)) * (1 - wait * .03), turn = l.turn + wait * .35 + k * k * 4.2;
        x = middle.x + Math.cos(turn) * r;
        y = middle.y + Math.sin(turn) * r;
        if (k === 1 || r < size * .55 && k > .6) {
          l.gone = now;
          pulse = Math.min(1, pulse + .12 + l.near * .3);
        }
      }
      if (l.gone) taken += l.size;
      const follow = l.px ? Math.min(1, dt * (state === 'gather' ? 14 : 5)) : 1;
      l.px += (x - l.px) * follow + (l.vx || 0) * dt;
      l.py += (y - l.py) * follow + (l.vy || 0) * dt;
      if (l.vx) { l.vx *= 1 - dt * 2; l.vy *= 1 - dt * 2; }
      if (state === 'gather' && !l.gone) l.tail.push([l.px, l.py, now]);
      while (l.tail.length && (now - l.tail[0][2] > .42 || l.tail.length > 60)) l.tail.shift();
      if (!calm && !l.gone && Math.random() < dt * (.5 + l.near * 1.6)) sow(l.px, l.py, l.color, 9);
    }

    // The large light grows by area, as if the small ones were poured into it: steadily, never past its size. It has all of it
    // before the last ones are in, for the moon does not grow any more.
    if (state === 'gather') target = big * Math.sqrt(clamp(taken / all / .7));
    speed += ((target - size) * 26 - speed * 10.2) * dt;
    size = Math.max(0, size + speed * dt);
    glow += ((state === 'done' ? 1 : size / big * .85) - glow) * Math.min(1, dt * (state === 'done' ? 1.6 : 4));      // no flash at the end: it settles
    pulse *= 1 - Math.min(1, dt * 5);
    face += ((state === 'done' ? 1 : state === 'gather' ? clamp(taken / all * 1.15 - .25) * .8 : 0) - face) * Math.min(1, dt * 3);
    risen += ((state === 'done' ? 1 : 0) - risen) * Math.min(1, dt * (state === 'done' ? 1.1 : 6));
    if (state === 'gather' && since > GATHER * .5 && lights.every(l => l.gone)) {      // the last one is in
      state = 'done';
      size = target = big;
      speed = 0;
      since = 0;
      for (let i = 0; i < 10; i++) sow(middle.x, middle.y, i % 5, 120);
      // New small lights come out of the dark, so that the dark is not empty.
      lights.forEach((l, i) => { if (i % 2) Object.assign(l, {gone: 0, r: 0, born: now + 1 + l.late * 3, px: 0}); });
      kept();
    }
    for (let n = Math.ceil(dt / .01), i = 0; i < n && fly && shown; i++) flight(dt / n);      // in small steps: its tail follows the bend
    // What they shed on the land: the 11 largest that are low enough, and the firefly of the start. It comes and goes slowly,
    // and follows their pulse only faintly, for a slope that flares up draws the eye.
    const low = l => l.gone || now < l.born || !l.px ? 0 : smooth(shore - h * .44, shore - h * .24, l.py);
    const reach = lights.map(l => l.size * low(l)), least = [...reach].sort((a, b) => b - a)[11] || 0;
    for (const [i, l] of [...lights, ...(fly ? [fly.light] : [])].entries()) {
      const {alpha, even = alpha} = shining(l), much = l.look || reach[i] > least ? even * low(l) * .5 : 0;
      l.shed = l.shed === undefined ? much : mix(l.shed, much, 1 - Math.exp(-dt * (state === 'gather' || l.gone ? 5 : .9)));
    }
    dust = dust.filter(d => (d.life -= dt) > 0);
    for (const d of dust) { d.x += d.vx * dt; d.y += d.vy * dt; d.vy += 14 * scale * dt; d.vx *= 1 - dt; d.vy *= 1 - dt; }
  }

  // The firefly at the start: it lights up in the middle, hovers there a moment, swings out onto the ring and goes once around it. It leaves the ring
  // behind it and is used up by the time it has closed. Slowly off and slowly in, at one pace for all of its way.
  const FLIGHT = 1.15, WAIT = .8, ENTRY = -1.3;       // seconds; where on the ring it arrives, as an angle
  function flight(dt) {
    fly.t += dt;
    const l = fly.light, x0 = middle.x, y0 = middle.y, ring = 145 * scale, x3 = x0 + Math.cos(ENTRY) * ring, y3 = y0 + Math.sin(ENTRY) * ring;
    const x2 = x3 + Math.sin(ENTRY) * ring * .62, y2 = y3 - Math.cos(ENTRY) * ring * .62, x1 = x0 - ring * .42, y1 = y0 - ring * .12;
    const curve = k => { const j = 1 - k, at = (a, b, c, d) => j * j * j * a + 3 * j * j * k * b + 3 * j * k * k * c + k * k * k * d; return [at(x0, x1, x2, x3), at(y0, y1, y2, y3)]; };
    const way = [0];
    let before = [x0, y0];
    for (let i = 1; i <= 32; i++) {
      const point = curve(i / 32);
      way.push(way[i - 1] + Math.hypot(point[0] - before[0], point[1] - before[1]));
      before = point;
    }
    fly.first = way[32] / (way[32] + TAU * ring);      // how much of the way is the curve
    const u = clamp((fly.t - WAIT) / FLIGHT), gone = u * u * (3 - 2 * u), done = gone * (way[32] + TAU * ring);
    fly.turn = clamp((gone - fly.first) / (1 - fly.first)) * TAU;
    if (done < way[32]) {
      const i = way.findIndex(v => v > done), k = (i - 1 + (done - way[i - 1]) / (way[i] - way[i - 1])) / 32, sway = Math.sin(k * Math.PI) ** 2 * 5 * scale;
      [l.px, l.py] = curve(k);
      const idle = smooth(0, .3, fly.t) * (1 - smooth(0, .3, k)) * scale;      // while it hovers
      l.px += Math.sin(now * 5) * sway + Math.sin(fly.t * 4.2) * 5 * idle;
      l.py += Math.cos(now * 6.3) * sway - Math.sin(fly.t * 5.7) * 4 * idle;
    } else [l.px, l.py] = [middle.x + Math.cos(ENTRY + fly.turn) * ring * bend(ENTRY + fly.turn), middle.y + Math.sin(ENTRY + fly.turn) * ring * bend(ENTRY + fly.turn)];
    const left = 1 - smooth(.6, 1, fly.turn / TAU), come = smooth(0, .4, fly.t) * fade();
    l.size = 2 + 19 * left;                     // its tail, too, gets thinner until it is the ring's line
    l.look = {r: 21 * scale * (1 + 1.5 * left) * (.94 + .06 * Math.sin(now * 9)), alpha: come * (fly.turn < TAU ? .35 + .65 * left : .35 * Math.exp(-(fly.t - WAIT - FLIGHT) * 7))};
    if (fly.scale !== scale) l.tail = [];
    fly.scale = scale;
    if (u < 1) l.tail.push([l.px, l.py, now]);
    while (l.tail.length && (now - l.tail[0][2] > .42 || l.tail.length > 60)) l.tail.shift();
    if (fly.turn && u < 1 && Math.random() < dt * 34) sow(l.px, l.py, l.color, 16);
    if (fly.turn > TAU * .7) fly.kept();
    if (!fly.quit && fly.t > WAIT + FLIGHT + 4) fly = null;
  }
  const fade = () => fly.quit ? clamp(1 - (now - fly.quit) / .4) : 1;

  // The ring while it is made: for each point of it how long ago the light passed there. Bright and in the light's color
  // at first, then it cools. Both ends of it fade out until they have met.
  function making(wide, base, extra) {
    const color = blend(colors.low, '#ffffff', .8);
    if (!g.createConicGradient) { g.strokeStyle = color; g.globalAlpha = clamp(base + extra * .4 * Math.exp(-Math.max(0, fly.t - WAIT - FLIGHT) / .7)); return; }
    const s = g.createConicGradient(ENTRY, middle.x, middle.y), made = fly.turn / TAU, met = smooth(WAIT + FLIGHT - .05, WAIT + FLIGHT + .3, fly.t);
    const places = [.01, .02, .035, .05];
    for (const at of [0, .006, .013, .02, .03]) places.push(Math.max(0, made - at));
    for (let i = 0; i <= 32; i++) places.push(i / 32);
    const over = smooth(.88, 1, made) * Math.exp(-Math.max(0, fly.t - WAIT - FLIGHT) / .7);      // what shines on past the place where it closes
    for (const at of places) {
      const gone = fly.first + at * (1 - fly.first), when = WAIT + FLIGHT * (.5 - Math.sin(Math.asin(1 - 2 * gone) / 3));
      const fresh = Math.max(Math.exp(-Math.max(0, fly.t - when) / .7), over * Math.exp(-at * 7)), end = mix(smooth(0, .05, at) * smooth(0, .03, made - at), 1, met);
      s.addColorStop(at, rgba(blend(color, blend(colors.lights[fly.light.color], '#ffffff', .45), fresh), fly.turn ? clamp((base + extra * fresh) * end) : .004));
    }
    g.strokeStyle = s;
    g.globalAlpha = 1;
  }

  function sow(x, y, color, push) {
    if (dust.length > 260) return;
    const a = Math.random() * TAU, v = push * scale * (.2 + Math.random());
    dust.push({x, y, vx: Math.cos(a) * v, vy: Math.sin(a) * v, color, life: .7 + Math.random() * 1.3, size: (1.6 + Math.random() * 2.4) * scale});
  }

  // What a light leaves behind it on its way in: a line that gets thinner and fainter
  function trail(l) {
    const t = l.tail, wide = l.size * scale * .3;
    if (t.length < 3) return;
    g.strokeStyle = colors.lights[l.color];
    g.lineCap = 'butt';
    for (let i = 2; i < t.length; i++) {
      const k = clamp(1 - (now - t[i][2]) / .42);
      g.globalAlpha = k * k * .34;
      g.lineWidth = Math.max(.6 * scale, wide * k);
      g.beginPath();
      g.moveTo((t[i - 2][0] + t[i - 1][0]) / 2, (t[i - 2][1] + t[i - 1][1]) / 2);
      g.quadraticCurveTo(t[i - 1][0], t[i - 1][1], (t[i - 1][0] + t[i][0]) / 2, (t[i - 1][1] + t[i][1]) / 2);
      g.stroke();
    }
  }

  function light(l) {
    if (l.gone || now < l.born) return;
    const {r, alpha} = shining(l);
    shine(l.color, l.px, l.py, r, alpha);
  }

  // How large and how bright a light is just now
  function shining(l) {
    if (l.look) return l.look;
    const come = l.born ? clamp((now - l.born) / 1.5) : 1, awake = Math.max(pull, state === 'gather' ? 1 : 0);
    const beat = mix(.12 + .88 * clamp(.55 + .75 * Math.sin(now * (.7 + l.s * 2.4) + l.a) + .2 * Math.sin(now * 2.9 + l.b)), 1, awake);
    const full = (.55 + l.near * .45 + awake * .3) * come;
    return {r: l.size * scale * (1.7 + awake * .5) * (.7 + .3 * beat), alpha: full * beat, even: full * mix(beat, .75, .55)};
  }

  // Three cloths of mist, one behind the other, at different speeds
  function drawMist(much) {
    for (const [i, [y, tall, pace]] of [[.34, .62, 5], [.52, .55, -8], [.74, .6, 12]].entries()) {
      const wide = Math.round(Math.max(w, h) * 1.7), x = Math.round(((now * pace * scale + i * w * .37) % wide + wide) % wide);
      g.globalAlpha = clamp(much * (.5 + glow * .35));
      for (const at of [x - wide, x]) g.drawImage(fog, 0, 0, 384, 96, at, Math.round(h * (y - tall / 2)), wide, Math.round(h * tall));
    }
  }

  // The land's corners, made when they are first needed
  let corners = null;
  const land = () => corners = corners || world.ground(...colors.land.map(world.rgb));

  // The graphics card's side of it: programs, textures, shapes
  function makePool() {
    const c = document.createElement('canvas'), gl = c.getContext('webgl2', {antialias: true});
    if (!gl) return null;
    const build = (text, corners) => {
      const program = gl.createProgram();
      for (const [kind, source] of [[gl.VERTEX_SHADER, corners || `#version 300 es
        void main() { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4. - 1., 0, 1); }`], [gl.FRAGMENT_SHADER, text]]) {
        const part = gl.createShader(kind);
        gl.shaderSource(part, source);
        gl.compileShader(part);
        gl.attachShader(program, part);
      }
      gl.linkProgram(program);
      return program;
    };
    for (const unit of [0, 1]) {
      gl.activeTexture(gl.TEXTURE0 + unit);
      gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.MIRRORED_REPEAT);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
    }
    // The driver takes up to a second or two over the programs; it does so by itself, and nothing here waits for it.
    const later = gl.getExtension('KHR_parallel_shader_compile'), names = ['water', 'clouds', 'sky', 'screen', 'land', 'ball'];
    const programs = [build(world.WATER), build(world.CLOUDS), build(world.SKY), build(world.SCREEN), build(world.LAND, world.LAND_AT), build(world.MOON, world.MOON_AT)];
    const texture = (unit, kind, wrap) => {
      gl.activeTexture(gl.TEXTURE0 + unit);
      gl.bindTexture(kind, gl.createTexture());
      for (const side of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.texParameteri(kind, side, wrap);
      gl.texParameteri(kind, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
      gl.texParameteri(kind, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    };
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    texture(2, gl.TEXTURE_2D_ARRAY, gl.REPEAT);
    gl.texImage3D(gl.TEXTURE_2D_ARRAY, 0, gl.R8, 32, 32, world.skins.length, 0, gl.RED, gl.UNSIGNED_BYTE, null);
    world.skins.forEach((skin, i) => gl.texSubImage3D(gl.TEXTURE_2D_ARRAY, 0, 0, 0, i, 32, 32, 1, gl.RED, gl.UNSIGNED_BYTE, skin));
    texture(3, gl.TEXTURE_2D, gl.REPEAT);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.R8, 64, 64, 0, gl.RED, gl.UNSIGNED_BYTE, world.ripple);
    texture(4, gl.TEXTURE_2D, gl.CLAMP_TO_EDGE);
    texture(5, gl.TEXTURE_2D, gl.CLAMP_TO_EDGE);
    const shape = data => {
      const own = gl.createVertexArray();
      gl.bindVertexArray(own);
      gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
      gl.bufferData(gl.ARRAY_BUFFER, data, gl.STATIC_DRAW);
      for (let i = 0; i < 4; i++) { gl.enableVertexAttribArray(i); gl.vertexAttribPointer(i, 3, gl.FLOAT, false, 48, i * 12); }
      gl.bindVertexArray(null);
      return {own, count: data.length / 12};
    };
    const shapes = {land: shape(land()), ball: shape(world.ball())};
    let ready = false;
    return {c, gl, scene: document.createElement('canvas'), sparks: document.createElement('canvas'), shapes, ...Object.fromEntries(names.map((name, i) => [name, programs[i]])), ready() {
      if (ready || later && !programs.every(p => gl.getProgramParameter(p, later.COMPLETION_STATUS_KHR))) return ready;
      const bad = programs.find(p => !gl.getProgramParameter(p, gl.LINK_STATUS));
      if (bad) {
        console.warn(gl.getProgramInfoLog(bad));
        pool = null;
        return false;
      }
      for (const p of programs) {
        gl.useProgram(p);
        for (const [name, unit] of Object.entries({above: 0, lights: 1, skins: 2, ripple: 3, picture: 4, face: 5})) gl.uniform1i(gl.getUniformLocation(p, name), unit);
      }
      return ready = true;
    }};
  }

  const tone = color => parts(color).map(v => v / 255);
  // Starts a program on `wide` by `tall` pixels of the card's canvas, at its lower left, and tells it what it wants to know
  function tell(name, values, wide, tall) {
    const {c, gl} = pool, own = pool[name];
    if (c.width !== w || c.height !== h) [c.width, c.height] = [w, h];
    gl.viewport(0, 0, wide, tall);
    gl.useProgram(own);
    for (const [key, value] of Object.entries(values)) {
      const v = [value].flat();
      gl['uniform' + v.length + 'f'](gl.getUniformLocation(own, key), ...v);
    }
  }
  // A program for a whole field of the picture, w by `tall` from row y down
  function paint(name, values, tall, y) {
    const {c, gl} = pool;
    tell(name, {size: [w, tall], ...values}, w, tall);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    g.drawImage(c, 0, h - tall, w, tall, 0, y, w, tall);
  }

  // A program with a shape; what it draws is then copied onto a canvas of its own
  function solid(name, shape, values, wide, tall, onto, lists = {}) {
    const {c, gl} = pool;
    tell(name, values, wide, tall);
    for (const [key, list] of Object.entries(lists)) gl[`uniform${list.length / 16}fv`](gl.getUniformLocation(pool[name], key), list);
    gl.enable(gl.DEPTH_TEST);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.bindVertexArray(shape.own);
    gl.drawArrays(gl.TRIANGLES, 0, shape.count);
    gl.bindVertexArray(null);
    gl.disable(gl.DEPTH_TEST);
    if (onto.width !== wide || onto.height !== tall) [onto.width, onto.height] = [wide, tall];
    const o = onto.getContext('2d');
    o.globalCompositeOperation = 'copy';
    o.drawImage(c, 0, h - tall, wide, tall, 0, 0, wide, tall);
  }

  // How large a step to the side is, one step away; and where in the picture a place of the valley is, and how large a step there
  const EYE = .95, focal = () => Math.min(h * 1.15, w * .95 + h * .12);
  const see = (x, y, z) => { const one = focal() / -z; return [w / 2 + x * one, shore - (y - EYE) * one, one]; };

  // The air: golden while the light gathers, silver when it is the moon
  const air = (below = 0) => ({
    lamp: [w / 2, shore + below - middle.y], foot: below, unit: h, power: clamp(glow) * (.95 + .2 * warm * risen),
    fog: tone(colors.fog), gold: tone(colors.lights[0]), cool: tone(blend(colors.lights[0], blend(colors.low, '#ffffff', .5), cooled)), front: shed,
  });

  // The moon's light goes out from it when it is made: over the clouds and the mountains and at last the water
  let shed = 0, cooled = 0;                     // how far it has come, in heights of the page
  function spread(dt) {
    if (state === 'done') { cooled = 1; shed = Math.min(4, since * (.55 + since * .5)); }
    else { cooled *= 1 - Math.min(1, dt * 6); if (cooled < .01) shed = 0; }
  }

  // The land, with what there is of it below the row of the horizon. The fireflies near it shine on it.
  const soil = document.createElement('canvas');
  const below = () => Math.round(h * .055);
  function drawLand() {
    const tall = shore + below();
    if (!able) return drawSketch(tall);
    const flies = new Float32Array(64), hues = new Float32Array(48);
    (fly ? [fly.light, ...lights] : lights).filter(l => l.px && l.shed > .002).sort((a, b) => b.shed * b.size - a.shed * a.size).slice(0, 15).forEach((l, i) => {
      flies.set([l.px, tall - l.py, l.size * scale * 3.6, l.shed], i * 4);
      hues.set(tone(blend(colors.lights[l.color], '#ffffff', .15)), i * 3);
    });
    if (size > 1 && risen < .99) {               // and the large one
      flies.set([middle.x, tall - middle.y, h * .5, clamp(size / big) * (1 - risen) * .55], 60);
      hues.set(tone(colors.lights[4]), 45);
    }
    solid('land', pool.shapes.land, {...air(below()), size: [w, tall], focal: focal(), dim: tone(colors.dim)}, w, tall, soil, {flies, hues});
  }

  // Without the graphics card: the same land, drawn once triangle by triangle, far ones first, as it is without the moon and
  // with it, and between the two after that
  let sketches = null;
  function sketch(power, tall) {
    const data = land(), order = Array.from({length: data.length / 36}, (_, i) => i);
    const far = i => data[i * 36 + 2] + data[i * 36 + 14] + data[i * 36 + 26] + (data[i * 36 + 11] > 2.5 ? 6 : 0);      // windows before their walls
    const mist = tone(colors.fog), dim = tone(colors.dim), silver = tone(blend(colors.low, '#ffffff', .5));
    order.sort((a, b) => far(a) - far(b));
    return layer(c => {
      c.lineWidth = .7;
      for (const i of order) {
        const p = [0, 12, 24].map(q => data.subarray(i * 36 + q, i * 36 + q + 12)), mean = q => (p[0][q] + p[1][q] + p[2][q]) / 3, at = p.map(q => see(q[0], q[1], q[2]));
        if (at.every(q => q[0] < 0) || at.every(q => q[0] > w)) continue;
        const [x, y, z, nx, ny, nz] = [0, 1, 2, 3, 4, 5].map(mean), long = Math.hypot(-x * .9, 95 - y, -120 - z * .5), window = mean(11) > 2.5;
        const light = Math.max(0, (nx * -x * .9 + ny * (95 - y) + nz * (-120 - z * .5)) / long * .62 + .38) ** 2 * .85 * power, sky = .34 + .66 * (ny * .5 + .5);
        const deep = clamp(1 - (1 - smooth(18, 290, -z) ** .72 * .95) * (1 - Math.exp(-Math.max(y, 0) / (.7 - z * .042)) * smooth(14, 90, -z) * .9)) * (window ? .28 : 1);
        const [sx, sy] = [(at[0][0] + at[1][0] + at[2][0]) / 3, (at[0][1] + at[1][1] + at[2][1]) / 3], glare = power * .3 * Math.exp(-Math.hypot((sx - w / 2) * .75, (sy - middle.y) * 1.15) / h * 4.2);
        c.fillStyle = c.strokeStyle = `rgb(${[0, 1, 2].map(q => {
          const own = mean(6 + q), here = window ? own * 1.15 : own * (dim[q] * sky + silver[q] * light);
          return Math.round(255 * clamp(mix(here, mist[q] * mix(1, .7, smooth(0, .4, (shore - sy) / h)) * (1 - .12 * power) + silver[q] * glare, deep)));
        })})`;
        c.beginPath();
        for (const [px, py] of at) c.lineTo(px, py);
        c.closePath();
        c.fill();
        c.stroke();                               // over the seams
      }
    }, w, tall);
  }
  function drawSketch(tall) {
    sketches = sketches || [sketch(0, tall), sketch(1, tall)];
    if (soil.width !== w || soil.height !== tall) [soil.width, soil.height] = [w, tall];
    const s = soil.getContext('2d');
    s.globalAlpha = 1;
    s.clearRect(0, 0, w, tall);
    s.drawImage(sketches[0], 0, 0);
    s.globalAlpha = clamp(glow);
    s.drawImage(sketches[1], 0, 0);
  }

  // The light of the windows: amber through and through, not white in the middle like the fireflies'
  let coal = null;
  const ember = () => coal = coal || layer(c => {
    const f = c.createRadialGradient(32, 32, 0, 32, 32, 32);
    for (const [at, much] of [[0, 1], [.25, .72], [.55, .26], [1, 0]]) f.addColorStop(at, `rgba(255,180,36,${much})`);
    c.fillStyle = f;
    c.fillRect(0, 0, 64, 64);
  }, 64, 64);
  function drawPanes() {
    g.globalCompositeOperation = 'lighter';
    for (const [i, [x, up, z, big]] of world.panes.entries()) {
      const [px, py, one] = see(x, up, z), r = one * (3.6 + big);
      g.globalAlpha = .115 + (calm ? 0 : .012 * Math.sin(now * 1.7 + i * 2.1));
      g.drawImage(ember(), px - r, py - r, r * 2, r * 2);
    }
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
  }

  // A little smoke from the chimney: soft puffs that rise slowly, spread and are gone. Each is where its age says, so there is
  // nothing to remember; with little motion wanted it stands still.
  let puff = null;
  function drawSmoke() {
    puff = puff || layer(c => {
      const r = random(9), im = c.createImageData(16, 16);
      for (let i = 0; i < 256; i++) { const d = Math.hypot(i % 16 - 7.5, (i >> 4) - 7.5) / 7.5; im.data.set([255, 255, 255, 255 * clamp(1.1 - d * 1.15 - r() * .16)], i * 4); }
      c.putImageData(im, 0, 0);
      c.globalCompositeOperation = 'source-in';
      c.fillStyle = blend(colors.low, '#ffffff', .5);
      c.fillRect(0, 0, 16, 16);
    }, 16, 16);
    const [px, py, one] = see(...world.chimney), LONG = 9, MANY = 20;
    g.globalCompositeOperation = 'source-over';
    for (let k = 0; k < MANY; k++) {
      const t = ((calm ? 3 : now) + k * LONG / MANY) % LONG, r = (.2 + .2 * t) * one;
      const over = .1 * t ** 1.55 + Math.sin(t * .9 - (calm ? 0 : now * .35)) * .07 * t, high = 1.05 * t - .035 * t * t;
      g.globalAlpha = (.2 + .1 * clamp(glow)) * smooth(0, .5, t) * (1 - t / LONG) ** 1.3;
      g.drawImage(puff, px + over * one - r, py - high * one - r, r * 2, r * 2);
    }
    g.globalAlpha = 1;
  }

  // Mist in long, soft cards over the water's edge: [where from the shore, how tall, how wide, how fast, where at first, how thick]
  const BEHIND = [[-.09, .22, 2.4, .005, .75, .5], [-.04, .17, 1.8, .008, .1, .62], [-.01, .14, 1.4, -.01, .55, .72]];
  let card = null;
  function drawCards(rows) {
    card = card || layer(c => {
      const r = random(5), im = c.createImageData(64, 16), grid = Array.from({length: 5 * 16}, r), at = (x, y) => grid[(y % 5) * 16 + x % 16];
      for (let y = 0; y < 16; y++) for (let x = 0; x < 64; x++) {
        const X = x / 10, Y = y / 7, i = Math.floor(X), j = Math.floor(Y), u = smooth(0, 1, X - i), v = smooth(0, 1, Y - j);     // long shreds that thin out slowly, up and down
        const n = mix(mix(at(i, j), at(i + 1, j), u), mix(at(i, j + 1), at(i + 1, j + 1), u), v);
        im.data.set([255, 255, 255, 255 * clamp(n * 1.15 - .08) * Math.sin(y / 15 * Math.PI) ** 1.6 * smooth(0, 16, Math.min(x, 63 - x))], (y * 64 + x) * 4);
      }
      c.putImageData(im, 0, 0);
    }, 64, 16);
    const tint = blend(blend(colors.fog, colors.low, .8), blend('#ffeeb8', '#dfeaff', smooth(.1, .8, risen)), clamp(glow) * .3);
    const painted = layer(c => { c.drawImage(card, 0, 0); c.globalCompositeOperation = 'source-in'; c.fillStyle = tint; c.fillRect(0, 0, 64, 16); }, 64, 16);
    g.globalCompositeOperation = 'source-over';
    for (const [y, tall, wide, pace, at, much] of rows) {
      const span = w + wide * h, x = ((now * pace * h * (calm ? .3 : 1) + at * span) % span + span) % span - wide * h;
      g.globalAlpha = much;
      g.drawImage(painted, x, shore + (y - tall / 2) * h, wide * h, tall * h);
    }
    g.globalAlpha = 1;
  }

  // The moon: a ball that turns, a little this way and that, with its own face
  const ball = document.createElement('canvas');
  let faced = false;
  function turnMoon() {
    if (moonWork) return moon;
    const {gl} = pool, n = Math.min(h, Math.ceil(big * 2.08));
    if (!faced) {
      gl.activeTexture(gl.TEXTURE5);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, layer(c => { c.fillStyle = colors.moon; c.fillRect(0, 0, 128, 128); c.drawImage(moon, 0, 0, 128, 128); }, 128, 128));
      faced = true;
    }
    solid('ball', pool.shapes.ball, {turn: calm ? 0 : Math.sin(now * .05) * .3}, n, n, ball);
    return ball;
  }

  // Whether the graphics card draws with us. Asked once for a frame: it may get ready in the middle of one, and what the first
  // half of the picture left out the second would look for.
  let able = false;
  function ask() {
    if (pool === undefined) pool = makePool();
    if (pool && pool.gl.isContextLost()) pool = null;      // from now on without it
    able = !!(pool && pool.ready());
  }

  let veil = null;
  function drawClouds() {
    paint('clouds', {
      ...air(), time: now * (calm ? .3 : 1) + 60, dim: tone(blend(colors.middle, colors.low, .4)), warm: tone(blend(colors.halo, blend(colors.lights[0], '#ffffff', smooth(.1, .8, risen)), .25)),
    }, shore, 0);
    // The moon with the same clouds going on across it: it shines through the thin of them. Fewest above its middle, where
    // the words stand, and most at its foot. One picture, or its soft edge would show as a line under the clouds.
    if (risen < .01) return;
    const reach = Math.ceil(size * 1.05), from = [middle.x - reach, middle.y - reach];
    veil = veil || document.createElement('canvas');
    if (veil.width !== reach * 2) veil.width = veil.height = reach * 2;
    const v = veil.getContext('2d'), fade = v.createRadialGradient(reach, reach * .8, 0, reach, reach, reach);
    v.globalCompositeOperation = 'copy';
    v.drawImage(pool.c, from[0], h - shore + from[1], reach * 2, reach * 2, 0, 0, reach * 2, reach * 2);
    v.globalCompositeOperation = 'source-atop';           // before the moon they are darker than it
    v.globalAlpha = .22;
    v.fillStyle = blend(colors.fog, colors.low, .45);
    v.fillRect(0, 0, reach * 2, reach * 2);
    v.globalAlpha = 1;
    v.globalCompositeOperation = 'destination-in';
    for (const [at, much] of [[0, .13], [.4, .23], [.7, .46], [.88, .68], [1, .76]]) fade.addColorStop(at, `rgba(0,0,0,${much * smooth(.3, 1, risen) * (1 - warm * .5)})`);
    v.fillStyle = fade;
    v.fillRect(0, 0, reach * 2, reach * 2);
    const face = turnMoon();                                // it is drawn where the clouds were, so not before they are here
    for (const how of ['destination-over', 'destination-in']) {
      v.globalCompositeOperation = how;
      v.drawImage(face, reach - size * 1.04, reach - size * 1.04, size * 2.08, size * 2.08);
    }
  }

  function drawWater() {
    // What it shows is the picture as it was last on the page, in its few colors.
    const y = shore, tall = h - y;
    if (!able) {                                  // without the graphics card: a mirror a row at a time, all of a row alike
      for (let row = 0; row < tall; row += 2) {
        const near = row / tall, wave = Math.sin(row * .9 / (.2 + near * 2) / scale + now * 1.6) * (1 + near * 7) * scale;
        g.globalAlpha = .9 - near * .4;
        g.drawImage(canvas, 0, Math.max(0, y - row * 1.45 - 3 + wave), w, 2, wave * .6 - 6 * scale, y + row, w + 12 * scale, 2);
      }
      g.globalCompositeOperation = 'lighter';
      for (const [x, up, z] of world.panes) {
        const [px, , one] = see(x, up, z);
        g.globalAlpha = .3;
        g.drawImage(ember(), px - one * .9, y - h * .02, one * 1.8, h * .17);
      }
      g.globalCompositeOperation = 'source-over';
      g.globalAlpha = 1;
      shade(g, y + tall * .5, h, [0, 'rgba(4,12,32,0)'], [1, 'rgba(4,12,32,.72)']);
      return;
    }
    const {gl, scene, sparks} = pool, half = [Math.ceil(w / 2), Math.ceil(y / 2)];
    for (const c of [scene, sparks]) if (c.width !== half[0] || c.height !== half[1]) [c.width, c.height] = half;
    scene.getContext('2d').drawImage(canvas, 0, 0, w, y, 0, 0, ...half);
    const s = sparks.getContext('2d');
    s.globalCompositeOperation = 'source-over';
    s.globalAlpha = 1;
    s.fillStyle = '#000';
    s.fillRect(0, 0, ...half);
    s.globalCompositeOperation = 'lighter';
    for (const l of fly && fly.light.look ? [...lights, fly.light] : lights) {
      if (l.gone || now < l.born || l.py > y) continue;
      const {r, alpha} = shining(l);
      s.globalAlpha = clamp(alpha);
      s.drawImage(glows[l.color], l.px / 2 - r * .36, l.py / 2 - r * .36, r * .72, r * .72);
    }
    // Low over the water, the windows' light draws long streaks toward us: here above it, for the mirror turns them over.
    for (const [i, [x, up, z, big]] of world.panes.entries()) {
      const [px, py, one] = see(x, up, z), r = one * (1.3 + big * .5), live = calm ? 1 : .93 + .07 * Math.sin(now * 1.7 + i * 2.1);
      for (const [long, much, wide] of [[.035, 1, 1], [.1, .8, .85], [.21, .62, .7]]) {
        s.globalAlpha = much * live;
        s.drawImage(ember(), (px - r * wide) / 2, (py - h * long) / 2, r * wide, (h * long + r) / 2);
      }
    }
    for (const [unit, picture] of [scene, sparks].entries()) {
      gl.activeTexture(gl.TEXTURE0 + unit);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, picture);
      gl.generateMipmap(gl.TEXTURE_2D);
    }
    paint('water', {
      high: y, scale, time: now * (calm ? .25 : 1), lamp: clamp(glow) * (.8 + .3 * warm * risen), wide: Math.max(size, scale),
      deep: tone(colors.deep), haze: tone(colors.fog), tint: tone(blend(colors.low, '#ffffff', .72)),
      gold: tone(blend(colors.lights[0], '#ffffff', .4)), cool: tone(blend(blend(colors.lights[0], colors.halo, cooled), '#ffffff', .4)), moon: [y - middle.y, h, shed],
    }, tall, y);
  }

  // The stars, each at its own pace; those near the large light pale in it
  function drawStars() {
    for (const q of stars) {
      const beat = calm ? .85 : .72 + .28 * Math.sin(now * q.pace + q.at);
      const near = ((q.x - middle.x) ** 2 + (q.y - middle.y) ** 2) / (big * 2.6) ** 2;
      g.globalAlpha = clamp((q.seen + q.big * .5) * beat * (1 - clamp(glow) * .8 * Math.exp(-near)));
      g.fillStyle = q.tint < .55 ? '#ffffff' : q.tint < .8 ? '#bcd4ff' : q.tint < .92 ? '#ffd9f0' : '#fff0c2';
      g.fillRect(q.x, q.y, 1, 1);
      if (q.big > .35) {                        // the big ones have four points
        g.globalAlpha *= .45;
        g.fillRect(q.x - 1, q.y, 3, 1);
        g.fillRect(q.x, q.y - 1, 1, 3);
      }
    }
    g.globalAlpha = 1;
  }

  function draw() {
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
    if (able) paint('sky', {...air(), middle: tone(colors.middle), top: tone(colors.top)}, shore, 0);
    else shade(g, 0, shore, [0, colors.top], [.55, colors.middle], [1, colors.fog]);
    drawStars();
    if (able) drawClouds();
    else drawMist(.35);
    g.globalCompositeOperation = 'lighter';
    for (const l of lights) if (l.near < .3) light(l);
    if (glow > .01) {
      const r = Math.max(w, h) * .75 * Math.min(1.15, .4 + glow * .6);
      shine(4, middle.x, middle.y, r, glow * .3 * (1 - risen));
      shine(0, middle.x, middle.y, r * .8, glow * .22 * (1 - risen));
      shine(5, middle.x, middle.y, r, glow * .11 * risen);
    }
    drawLarge();
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
    drawLand();
    g.drawImage(soil, 0, 0);
    drawSmoke();
    drawPanes();
    drawCards(BEHIND);
    drawLights();
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
    drawWater();
    g.globalAlpha = 1;
    g.drawImage(soil, 0, shore, w, below(), 0, shore, w, below());
    g.save();                                    // the mist from behind reaches out over the water, where it thins out
    g.beginPath();
    g.rect(0, shore, w, h);
    g.clip();
    drawCards(BEHIND);
    g.restore();
    drawCards([[.002, .125, 1.9, .008, .3, .78], [.028, .1, 1.7, -.008, .8, .5], [.08, .12, 2.2, .012, .15, .45], [.14, .1, 2.4, -.011, .6, .26]]);
    g.save();                                    // what is in front of the water
    g.beginPath();
    g.rect(0, shore, w, h);
    g.clip();
    drawLights(true);
    g.restore();
  }

  // The ring, of 20 straight pieces; how far from the middle it is in a direction, for a circle of 1
  const SIDES = 20, bend = a => { const s = TAU / SIDES, k = (((a - ENTRY) % s) + s) % s; return Math.cos(s / 2) / Math.cos(k - s / 2); };
  function ringPath(r, turn) {
    const at = a => g.lineTo(middle.x + Math.cos(a) * r * scale * bend(a), middle.y + Math.sin(a) * r * scale * bend(a));
    for (let k = 0; k * TAU / SIDES < turn; k++) at(ENTRY + k * TAU / SIDES);
    at(ENTRY + turn - 1e-6);
    if (turn >= TAU) g.closePath();
  }

  function drawLights(all) {
    g.globalCompositeOperation = 'lighter';
    if (size < big * .3 && state !== 'done') {      // the empty place
      const empty = 1 - clamp(size / (big * .3)), lit = Math.max(pull, warm * .4);
      g.strokeStyle = blend(colors.low, '#ffffff', .8);
      g.beginPath();
      // While the page is still dark a stub of the ring, some of it, half of it and all of it are drawn, too faint to be seen:
      // the first time takes the graphics card a tenth of a second, and that would show when the firefly sets out.
      const early = fly && !fly.turn ? [.05, 1, 3, TAU][shown - 2] : 0;
      ringPath(145 - pull * 7, fly ? fly.turn || early || 0 : TAU);
      for (const [wide, bright, extra] of fly && !fly.turn && !early ? [] : [[1.4 + lit * 1.6, .16 + lit * .4 + .05 * Math.sin(now * 1.6), .8], [7, lit * .1, .2], [17, lit * .06, .1], [34, lit * .035, .05]]) {
        g.lineWidth = Math.max(1, wide * scale * 1.35);               // the ring, and its glow
        if (fly) making(wide, bright * empty * fade(), extra * empty * fade());
        else g.globalAlpha = bright * empty;
        g.stroke();
      }
    }
    if (state === 'gather' || state === 'done') for (const l of lights) trail(l);
    for (const l of lights) if (l.near >= .3 || all) light(l);
    if (fly && fly.light.look) {
      trail(fly.light);
      light(fly.light);
    }
    for (const d of dust) shine(d.color, d.x, d.y, d.size * 2.2, clamp(d.life) * .9);
  }

  // Moonlight in the air: rings of brightness [how far out, how bright], one running into the next
  function aureole(reach, steps, much, color = colors.halo) {
    const s = g.createRadialGradient(middle.x, middle.y, 0, middle.x, middle.y, reach);
    for (const [at, bright] of steps) s.addColorStop(at, rgba(color, bright));
    g.globalAlpha = clamp(much);
    g.fillStyle = s;
    g.fillRect(middle.x - reach, middle.y - reach, reach * 2, reach * 2);
  }

  // The large light, which becomes the moon
  function drawLarge() {
    if (size > .5) {
      const reach = size * mix(1.16, .96, smooth(0, .3, risen));      // it goes behind the moon as it cools, or its rim would stay as a ring
      const live = .012 * (1 - risen);
      shine(0, middle.x, middle.y, size * 4.2, (.4 + pulse * .12) * (1 - risen));
      shine(4, middle.x, middle.y, size * 2.7, (.7 + pulse * .1) * (1 - risen));
      g.globalCompositeOperation = 'source-over';
      if (risen < .99) {
        const s = g.createRadialGradient(middle.x, middle.y, 0, middle.x, middle.y, reach);
        s.addColorStop(0, '#ffffff');
        s.addColorStop(.6, '#fffff6');
        s.addColorStop(.8, 'rgba(255,255,240,.97)');
        s.addColorStop(.9, rgba(blend(colors.lights[4], '#ffffff', .4), .6));
        s.addColorStop(1, rgba(colors.lights[4], 0));
        g.fillStyle = s;
        g.globalAlpha = 1 - risen * risen;
        g.beginPath();
        for (let i = 0; i <= 72; i++) {
          const a = i / 72 * TAU, r = reach * (1 + live * (Math.sin(a * 3 + now * 2.6) + .6 * Math.sin(a * 5 - now * 3.7) + .4 * Math.sin(a * 2 + now * 1.3)));
          g.lineTo(middle.x + Math.cos(a) * r, middle.y + Math.sin(a) * r);
        }
        g.fill();
      }
      if (face > .01) {
        while (moonWork && !moonWork.next().done);
        moonWork = null;
        g.globalAlpha = clamp(face * 1.03);
        if (veil && risen >= .01 && able) g.drawImage(veil, middle.x - veil.width / 2, middle.y - veil.height / 2);
        else g.drawImage(able ? turnMoon() : moon, middle.x - size * 1.04, middle.y - size * 1.04, size * 2.08, size * 2.08);
        g.globalCompositeOperation = 'lighter';            // it shines by itself, and golden while it is made
        aureole(size * 1.3, [[0, .85], [.62, .8], [.76, .5], [.88, .16], [1, 0]], (1 - risen) ** 2, colors.lights[4]);
        // Its light in the air, over it and the clouds alike
        for (const much of [risen, risen * warm * .5]) aureole(size * 3.4, [[0, .08], [.14, .1], [.22, .14], [.29, .18], [.34, .17], [.4, .12], [.52, .06], [.72, .026], [1, 0]], much);
      }
    }
  }

  // The picture fades in when it can be drawn as it is meant to be, or after three seconds as it can be.
  let last = performance.now(), shown = 0;
  function frame(t) {
    requestAnimationFrame(frame);               // first, so that one bad frame is not the end of it
    ask();
    const dt = Math.min(.1, Math.max(0, t - last) / 1000);
    last = t;
    pace = mix(pace, dt, .04);
    if (pace > .032 && detail > .4) {           // too much for this computer: fewer pixels
      detail *= .7;
      pace = 0;
      plant();
    }
    if (moonWork && moonWork.next().done) moonWork = null;
    step(dt);
    spread(dt);
    if (!able && !shown && pool !== null && now < 3) return;      // the graphics card is not ready yet: nothing to be seen so far
    draw();
    if (able) {
      const {c, gl} = pool;
      gl.activeTexture(gl.TEXTURE4);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, g.canvas);
      tell('screen', {size: [w, h]}, w, h);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
      view.drawImage(c, 0, 0);
    } else view.drawImage(g.canvas, 0, 0);
    shown++;
    if (shown > 12) canvas.style.opacity = 1;                    // the first ones are only to get ready: see drawLights
  }
  kindle();
  plant();
  wake();
  let later, small = Math.hypot(innerWidth, innerHeight) < 600;
  const grow = () => {
    plant();
    if (small) wake();                          // they had no room yet
    small = Math.hypot(innerWidth, innerHeight) < 600;
  };
  addEventListener('resize', () => { clearTimeout(later); later = setTimeout(grow, 120); });
  requestAnimationFrame(frame);

  return {
    hover(on) { near = on; },
    call(on) { called = on; if (!on) hand = null; },
    point(x, y) { hand = {x: x * scale, y: y * scale}; },
    enter() {
      if (calm) return Promise.resolve();
      return new Promise(kept => { fly = {kept, t: 0, turn: 0, light: {size: 21, near: 1, color: 0, tail: [], gone: 0, born: 0, px: 0, py: 0, shed: 0}}; });
    },
    gather() {
      if (fly && !fly.quit) fly.quit = now;      // the firefly and what there is of the ring make way
      if (state === 'done') { size = 0; speed = 0; }
      state = 'gather';
      since = target = 0;
      const from = l => Math.hypot(l.px - middle.x, l.py - middle.y);
      [...lights].sort((a, b) => from(a) - from(b)).forEach((l, i, all) => Object.assign(l, {gone: 0, born: 0, r: 0, order: i / (all.length - 1)}));
      return new Promise(done => { kept = done; });
    },
    scatter() {
      if (fly && fly.quit) fly = null;
      state = 'idle';
      target = 0;
      for (const l of lights) {
        const a = Math.atan2(l.py - middle.y, l.px - middle.x), v = (500 + Math.random() * 500) * scale;
        Object.assign(l, {gone: 0, r: 0, vx: Math.cos(a) * v, vy: Math.sin(a) * v});
      }
    },
  };
}
