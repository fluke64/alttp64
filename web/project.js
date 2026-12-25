// What the page has to know about this project. The rest of it (web/page.html, web/lights.js, web/valley.js) serves any
// project that makes a file out of the player's own.
const PROJECT = {
  name: 'alttp64',
  word: 'builder',
  drop: 'Drag or open your copy here',
  kinds: 'USA version, .sfc, .smc or .zip',
  accept: '.sfc,.smc,.zip',
  wrong: 'Wrong Game',
  saves: 'alttp64.z64',
  colors: {
    top: '#050a20', middle: '#12285c', low: '#4f7db8', moon: '#eef4ff', halo: '#b9d3ff',
    fog: '#2c568c', dim: '#41609f', deep: '#07183a',
    land: ['#2c6f66', '#656ca8', '#c9d6f6', '#236a62'],      // meadow, rock, snow, boughs
    lights: ['#ffd650', '#daff62', '#ffc24a', '#ecff80', '#fff4a8'],
  },

  // The player's file, checked. Throws an Error with a few words for the page in `brief` if it is not the right one.
  check: (bytes, name) => Converter.findRom(bytes, name),
  // The new file, from the checked one and the engine
  make: (rom, engine) => Converter.makeCartridge(engine, Converter.makeAssets(rom)),
};
