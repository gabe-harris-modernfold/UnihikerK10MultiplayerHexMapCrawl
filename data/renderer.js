// ── Weather particle system ───────────────────────────────────────
const weatherParticles = (typeof WeatherParticleSystem === 'undefined')
  ? null : new WeatherParticleSystem();
const lightningSystem = (typeof LightningSystem === 'undefined')
  ? null : new LightningSystem();
const bikeDust = (typeof BikeDust === 'undefined')
  ? null : new BikeDust();
const quakeField = (typeof QuakeField === 'undefined')
  ? null : new QuakeField();
// Space debris coming down (debris-field.js), fed by the 'debris' event.
const debrisField = (typeof DebrisField === 'undefined')
  ? null : new DebrisField();
// The Bright Bad Idea going up (flare-field.js), fired from _evItemResult.
const flareField = (typeof FlareField === 'undefined')
  ? null : new FlareField();
const fireField = (typeof FireField === 'undefined')
  ? null : new FireField();
// The Understory (eco-field.js, docs/ecology-spec.md): veins, fruiting
// bodies, daisies and scars, fed by the `eco` message in network.js.
const ecoField = (typeof EcoField === 'undefined')
  ? null : new EcoField();
// Footprints and tire tracks (trail-field.js): the server's per-hex bits, plus
// the direction of travel network.js records from every move it hears.
const trailField = (typeof TrailField === 'undefined')
  ? null : new TrailField();
// The ground between the events (ground-fx.js): water that sways and
// glitters, heat shimmer, gusts over grass, glass glints, cloud shadows and
// dust devils, all on wind.js's one wind.
const groundFx = (typeof GroundFx === 'undefined')
  ? null : new GroundFx();

// Storm hexes ({x, y, spread, intensity} in screen space) collected during
// this frame's terrain pass — consumed by renderWeatherOverlay() afterward
// so rain/lightning only ever appear over the clumps the storm field
// actually darkened, never the whole screen.
let stormyHexesThisFrame = [];
// Quake fault-line pixel positions collected the same way: quakeId -> array
// of {x, y} indexed by the cell's order along the line (gaps where a cell
// isn't currently on screen), consumed by renderQuakeOverlay() afterward.
let quakePixelsThisFrame = new Map();
// Burning-hex pixel anchors ({x, y, spread, intensity}) collected during
// this frame's terrain pass — consumed by emitFire() afterward, same
// handoff pattern as stormyHexesThisFrame.
let fireHexesThisFrame = [];
// Pixel positions of hexes the quake leveled from Settlement to Open Scrub —
// these get an extra, heavier burst of dust on top of the regular fault-line
// dust to sell "a settlement just got flattened" rather than an ordinary shake.
let quakeConvertedPixelsThisFrame = [];
// Underground: pixel centres of every open cell in sight while a surface quake
// is shaking -- where renderTunnelTremor() sifts grit down from the ceiling.
let tunnelTremorPixelsThisFrame = [];
// Underground: every lit tunnel cell on screen this frame (tunnel-board.js,
// "Section lights") -- { x, y, level, op, terrain }. The darkness passes cut
// holes for them and renderTunnelLights() hangs the fittings over them.
let tunnelLitThisFrame = [];
// "q_r" of every hex drawn with an atlas tile this frame. Those tiles carry
// their own edge line (and a prop standing up from the hex in front covers
// it, as it should), so renderGridLines() leaves them alone.
const tiledHexes = new Set();
let weatherNow = Date.now();

const LIGHTNING_MIN_GAP_MS   = 3200;
const LIGHTNING_STRIKE_CHANCE = 0.02; // rolled once per eligible frame after the gap elapses
const ARC_MIN_GAP_MS   = 4200;
const ARC_STRIKE_CHANCE = 0.02; // chem storm's hex-to-hex arc, same cadence idea as the sky strike
const QUAKE_DUST_CHANCE = 0.28; // rolled twice per frame per active quake
const QUAKE_CONVERTED_DUST_CHANCE = 0.8; // rolled several times per frame per leveled-settlement hex
// Underground the tremor only shakes grit loose -- a light sift spread over
// the open cells in view, not the fault-line cloud. Rolled this many times a
// frame at this chance x the quake envelope.
const QUAKE_TUNNEL_SIFT_ROLLS  = 2;
const QUAKE_TUNNEL_SIFT_CHANCE = 0.25;
// The flat (non-soft) storm wash clips to the hex, so two washed neighbours
// meet along a shared edge. Clipping short of the cell left an unwashed
// hairline between every pair and the band read as a mosaic of tiles rather
// than one weather front; clipping exactly on the edge still leaves canvas's
// antialiased clip covering ~half the boundary pixel from each side. A hair
// of bleed past the edge makes the two clips overlap so the seam closes.
// Pixels, not a ratio: the seam is a ~1px rasterisation artifact at every
// zoom, so it must not grow with HEX_SZ.
const STORM_WASH_BLEED = 0.75;

// ── Smooth animation state ────────────────────────────────────────
// face: which way the pawn's bike points, +1 right as painted, -1 mirrored.
// dq, dr: how far the marker moved this frame (what the bike's dust feeds on).
// bike: how much of the Motorbike is on the map, 0..1 (easeBikes()); null
// until the seat is first drawn, so it starts where it belongs. kick: seconds
// into a kick-start, null when there is none.
const renderPos = Array.from({ length: MAX_PLAYERS }, () => ({ q: 0, r: 0, face: 1, dq: 0, dr: 0, bike: null, kick: null }));

// ── Name-tag width cache ──────────────────────────────────────────
// Avoids a ctx.measureText() call every frame per visible player.
// Keyed by player index; invalidated when tag text or font size changes.
const nameWidthCache = new Array(MAX_PLAYERS).fill(null);

// ── Surveyed cells ────────────────────────────────────────────────
// Cells revealed by the SURVEY action, one ring past normal vision radius, or
// by a reveal item (Static Chew, the flare, Diary, Pendulum), its param in
// rings past it. While they are out they ARE the edge of sight: the sight fade and the fog
// ramp behind it step out onto them (sightEdgeR()). Cleared whenever the
// local player moves.
const surveyedCells = new Set(); // 'q_r' keys — populated from network.js (cross-file; ignore S4158)
/* global displayAP, nightFade, fireHexPhase */

// Stable 1..N permutation keyed by (q,r) — non-positional reference number.
const hexLabel = (() => {
  const N = MAP_COLS * MAP_ROWS;
  const arr = new Array(N);
  for (let i = 0; i < N; i++) arr[i] = i + 1;
  let seed = 0x9E3779B1;
  const rand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 0x100000000;
  };
  for (let i = N - 1; i > 0; i--) {
    const j = Math.floor(rand() * (i + 1));
    [arr[i], arr[j]] = [arr[j], arr[i]];
  }
  return arr;
})();

// ── Hex math (flat-top) ─────────────────────────────────────────
function hexToPixel(q, r, size) {
  return { x: size * 1.5 * q, y: size * (SQRT3 / 2 * q + SQRT3 * r) };
}

function hexDist(q1, r1, q2, r2) {
  const dq = q2 - q1, dr = r2 - r1;
  return (Math.abs(dq) + Math.abs(dq + dr) + Math.abs(dr)) / 2;
}
function hexDistWrap(q1, r1, q2, r2) {
  let min = Infinity;
  for (let dq = -1; dq <= 1; dq++)
    for (let dr = -1; dr <= 1; dr++)
      min = Math.min(min, hexDist(q1, r1, q2 + dq * MAP_COLS, r2 + dr * MAP_ROWS));
  return min;
}

function drawHexPath(ctx, cx, cy, size) {
  ctx.beginPath();
  for (let i = 0; i < 6; i++) {
    const a = Math.PI / 3 * i;
    i === 0 ? ctx.moveTo(cx + size * Math.cos(a), cy + size * Math.sin(a))
            : ctx.lineTo(cx + size * Math.cos(a), cy + size * Math.sin(a));
  }
  ctx.closePath();
}

// ── Canvas setup ─────────────────────────────────────────────────
const canvas = document.getElementById('hexCanvas');
const ctx    = canvas.getContext('2d');
let HEX_SZ    = 56;
// CSS-pixel dimensions used throughout the render loop.
// canvas.width/height hold physical pixels (= cssWidth/Height × devicePixelRatio).
let cssWidth  = 0;
let cssHeight = 0;

// One step is a ratio, not a pixel delta — 3 steps each way walks the whole
// 28..92px range, so the controls are never more than a few clicks from either
// end (linear 4px steps took eight).
const ZOOM_STEP_FACTOR = 1.25;
const ZOOM_STEP_MAX    = 3;
let   zoomStep      = (() => {
  const v = Number.parseInt(localStorage.getItem(MAP_ZOOM_STORAGE_KEY) ?? '0');
  return Number.isFinite(v) ? Math.max(-ZOOM_STEP_MAX, Math.min(ZOOM_STEP_MAX, v)) : 0;
})();

// Hex size the viewport alone would pick, before any zoom is applied.
function baseHexSize() {
  return Math.max(HEX_SZ_MIN, Math.min(HEX_SZ_MAX, Math.floor(cssWidth / HEX_SZ_VIEWPORT_DIVISOR)));
}

// Recompute HEX_SZ from the current viewport + zoomStep. Cheap: no canvas
// buffer reallocation, so wheel/pinch can call it every tick.
function hexSizeForStep(step) {
  return Math.round(Math.max(MAP_ZOOM_MIN_PX,
    Math.min(MAP_ZOOM_MAX_PX, baseHexSize() * Math.pow(ZOOM_STEP_FACTOR, step))));
}
function applyLayout() { HEX_SZ = hexSizeForStep(zoomStep); }

// True when another step in this direction would change nothing (clamped).
function zoomAtLimit(dir) {
  const step = Math.max(-ZOOM_STEP_MAX, Math.min(ZOOM_STEP_MAX, zoomStep + dir));
  return hexSizeForStep(step) === HEX_SZ;
}

function setZoomStep(step) {
  const next = Math.max(-ZOOM_STEP_MAX, Math.min(ZOOM_STEP_MAX, Math.round(step)));
  if (next === zoomStep) { updateZoomUI(); return; }
  zoomStep = next;
  try { localStorage.setItem(MAP_ZOOM_STORAGE_KEY, String(zoomStep)); } catch { /* private mode */ }
  applyLayout();
  updateZoomUI();
}
function nudgeZoom(delta) { setZoomStep(zoomStep + delta); }
function resetZoom()      { setZoomStep(0); }
function getZoomStep()    { return zoomStep; }

// Zoom readout + button disabled-look. Defined here so every entry point
// (buttons, wheel, pinch, keyboard) funnels through setZoomStep().
let zoomChipTimer = null;
function updateZoomUI() {
  const inBtn  = document.getElementById('zoom-in-btn');
  const outBtn = document.getElementById('zoom-out-btn');
  if (inBtn)  inBtn.classList.toggle('zoom-limit',  zoomAtLimit(+1));
  if (outBtn) outBtn.classList.toggle('zoom-limit', zoomAtLimit(-1));
  const chip = document.getElementById('zoom-chip');
  if (!chip) return;
  chip.textContent = (HEX_SZ / baseHexSize()).toFixed(2).replace(/0$/, '') + '×';
  chip.classList.add('show');
  clearTimeout(zoomChipTimer);
  zoomChipTimer = setTimeout(() => chip.classList.remove('show'), 1100);
}

function resize() {
  const wrap = document.getElementById('canvas-wrap');
  const dpr  = window.devicePixelRatio || 1;
  cssWidth   = wrap.clientWidth;
  cssHeight  = wrap.clientHeight;
  canvas.width  = cssWidth  * dpr;
  canvas.height = cssHeight * dpr;
  canvas.style.width  = cssWidth  + 'px';
  canvas.style.height = cssHeight + 'px';
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);  // reset any prior transform then scale
  applyLayout();
}
window.addEventListener('resize', resize);
canvas.addEventListener('wheel', (e) => {
  e.preventDefault();
  nudgeZoom(e.deltaY > 0 ? -1 : 1);
}, { passive: false });
resize();

document.getElementById('zoom-in-btn') ?.addEventListener('click', () => nudgeZoom(+1));
document.getElementById('zoom-out-btn')?.addEventListener('click', () => nudgeZoom(-1));
document.getElementById('zoom-reset-btn')?.addEventListener('click', resetZoom);
// Reflect the restored zoom on the buttons without flashing the chip on load.
(() => { const c = document.getElementById('zoom-chip'); updateZoomUI(); c?.classList.remove('show'); })();

// ── Pixel glyphs ───────────────────────────────────────────────────
// Tinted copies of one 16px cell from the glyph strip, keyed `${idx}|${color}`.
const _glyphTints = new Map();
function _glyphTile(idx, color) {
  const key = idx + '|' + color;
  let c = _glyphTints.get(key);
  if (c) return c;
  c = document.createElement('canvas');
  c.width = c.height = GLYPH_CELL;
  const g = c.getContext('2d');
  g.drawImage(glyphImg, idx * GLYPH_CELL, 0, GLYPH_CELL, GLYPH_CELL, 0, 0, GLYPH_CELL, GLYPH_CELL);
  g.globalCompositeOperation = 'source-in';   // recolour, keep alpha
  g.fillStyle = color;
  g.fillRect(0, 0, GLYPH_CELL, GLYPH_CELL);
  _glyphTints.set(key, c);
  return c;
}

/**
 * Draw a glyph from the sprite strip with its top-left at (x, y).
 * Nearest-neighbour when enlarging (keeps the pixel look); bilinear when
 * shrinking below 16px so no rows drop out. No-op until the strip loads.
 */
function drawGlyph(ctx, idx, x, y, size, color = '#FFF', alpha = 1) {
  if (idx == null || idx < 0 || !glyphImg.loaded) return;
  const px = Math.max(1, Math.round(size));
  ctx.save();
  ctx.globalAlpha = alpha;
  ctx.imageSmoothingEnabled = px < GLYPH_CELL;
  ctx.drawImage(_glyphTile(idx, color), Math.round(x), Math.round(y), px, px);
  ctx.restore();
}

/**
 * Draw terrain icon centered in a hex cell.
 * @param {CanvasRenderingContext2D} ctx - Canvas context
 * @param {number} cx - Center X coordinate
 * @param {number} cy - Center Y coordinate
 * @param {number} hexSz - Hex size in pixels
 * @param {number} terrainIdx - Terrain type index
 * @param {boolean} hasResource - Whether cell has a resource (affects positioning/opacity)
 */
function drawTerrainIcon(ctx, cx, cy, hexSz, terrainIdx, hasResource) {
  const t = TERRAIN[terrainIdx];
  if (!t) return;
  const sz   = Math.max(10, hexSz * ICON_SIZE_SCALE);
  const offY = hasResource ? -hexSz * 0.42 : 0;
  // Glyph strip index 0..11 == terrain index
  drawGlyph(ctx, terrainIdx, cx - sz / 2, cy + offY - sz / 2, sz, '#FFF', hasResource ? 0.45 : 0.7);
}

/**
 * Draw resource icon centered on a hex cell.
 * Used for Water, Fuel, Medicine, Scrap (Food uses forage-animal PNG instead).
 */
function drawResourceIcon(ctx, cx, cy, hexSz, resourceType) {
  const idx = RES_GLYPH[resourceType] ?? -1;
  if (idx < 0) return;
  const sz = Math.max(10, hexSz * ICON_SIZE_SCALE);
  drawGlyph(ctx, idx, cx - sz / 2, cy - sz / 2, sz, '#FFF', 0.3);
}

// A survivor with the Motorbike (items.cfg id 26, the vehicle slot) equipped
// rides it on the map: the user's painting of the chopper (bikeSprite(),
// engine.js), cut out like the caravan. Every seat's eq[] is in the state
// broadcast, so everyone sees who is riding. BIKE_RIDER is the portrait in
// the bike's 272 px cell: x, y where its centre goes -- sat on the seat behind
// the tank, so the ape-hangers reach up to it -- and r, its radius in cell px,
// which sets the bike's scale (the bike comes out ~1.05*HEX_SZ across).
// BIKE_ART is the painted part of the cell; the middle of rider-plus-bike is
// what sits on the hex centre, and its bottom is where the tyres meet the
// ground. rearX, rearY: where the back tyre does, which is where the dust
// comes from (bike-dust.js). exhX, exhY: the tailpipe's mouth, where a
// kick-start's smoke comes out.
const BIKE_RIDER = { x: 54, y: 44, r: 70.7 };
const BIKE_ART   = { left: 3, top: 33, right: 268, bottom: 239, rearX: 42, rearY: 200, exhX: 36, exhY: 179 };
const MOTORBIKE_ITEM = 26;

// A Motorbike that has run dry: today's fuel is not paid for, so it gives no
// AP. It stays equipped -- the saddlebags still count -- but it fades off the
// map until the first fuel that turns up starts it again (kickStartItems(),
// inventory_items.hpp). The tick's "uf" says so for every seat. A board
// older than the kick-start sends no "uf": there, it is dawn's "unf" plus an
// empty pack, and a seat whose dawn we missed is judged on its fuel alone.
function bikeStalled(p) {
  const slot = p.eq ? p.eq.indexOf(MOTORBIKE_ITEM) : -1;
  if (slot < 0) return false;
  if (p.uf !== undefined) return !!(p.uf & (1 << slot));
  if ((p.inv?.[2] | 0) >= (getItemMods(MOTORBIKE_ITEM)?.fuelCost ?? 1)) return false;   // inv[2] = Fuel
  return p.unf === undefined || !!(p.unf & (1 << slot));
}

// A bike that comes to life -- fuel turned up for a stalled one
// (kickStartItems), or it went on -- is kick-started, not faded in. It is
// there in BIKE_MOUNT_S with the rider up on it. Two kicks only cough, and the
// third catches in a blast of exhaust and shakes the whole bike until it
// settles to an idle. Seconds from the moment the tick says it runs. A stomp's
// time is the bottom of the kick, when the smoke comes out. The K10 plays
// SFX_KICKSTART (snd-sfx.hpp) to the same clock.
const BIKE_MOUNT_S = 0.3;
const KICK_STOMPS  = [0.6, 1.1, 1.6];
const KICK_CATCH   = 1.6;                 // the last stomp is the one that catches
const KICK_END_S   = 2.6;
// The kick-start's smoke, by that clock: [time, what] (BikeDust.exhaust).
const KICK_SMOKE = [[0.6, 'cough'], [1.1, 'cough'], [1.17, 'cough'],
                    [KICK_CATCH, 'catch'], [KICK_CATCH + 0.07, 'catch'], [KICK_CATCH + 0.16, 'catch']];
for (let t = KICK_CATCH + 0.26; t < KICK_END_S - 0.15; t += 0.13) KICK_SMOKE.push([t, 'putt']);

// Eases every seat's renderPos.bike toward 1 while its Motorbike runs and 0
// while it is stalled or not equipped, over BIKE_FADE_S: the bike fades away
// when the fuel runs out (and on an unequip). Coming back it is kick-started
// instead: renderPos.kick is the seconds since it began (null when not), and
// kick0 is last frame's, so each puff of smoke goes out once. A seat just come
// online starts at its target rather than fading in from nothing.
const BIKE_FADE_S = 0.9;
let bikeClock = 0;
function easeBikes() {
  const now = performance.now();
  const dt  = bikeClock ? Math.min(0.1, (now - bikeClock) / 1000) : 0;
  bikeClock = now;
  for (let i = 0; i < MAX_PLAYERS; i++) {
    const p = players[i], rp = renderPos[i];
    if (!p.on) { rp.bike = null; rp.kick = null; continue; }
    const want = p.eq?.includes(MOTORBIKE_ITEM) && !bikeStalled(p) ? 1 : 0;
    const was  = rp.run;
    rp.run = want;
    if (rp.bike === null) { rp.bike = want; rp.kick = null; continue; }
    if (!want) rp.kick = null;
    else if (was === 0) { rp.kick = 0; rp.kick0 = 0; }
    else if (rp.kick !== null) {
      rp.kick0 = rp.kick;
      rp.kick += dt;
      if (rp.kick > KICK_END_S) rp.kick = null;
    }
    const step = dt / (rp.kick !== null ? BIKE_MOUNT_S : BIKE_FADE_S);
    rp.bike = want > rp.bike ? Math.min(want, rp.bike + step) : Math.max(want, rp.bike - step);
  }
}

// Where a kick-start has the rider and the bike, t seconds in, in portrait
// radii (down is +). On each kick the rider rises on the pegs and stamps down
// on the lever (rider), and the bike sinks on its springs under the stamp
// (squat). Once it catches it shudders (sx, sy): hard at first, then a
// tremble that dies away. The shudder is hashed noise, not a wave, because
// an engine catching is ragged.
function kickPose(t) {
  const ss = (x) => x * x * (3 - 2 * x);
  let d = 0;
  for (const ts of KICK_STOMPS) {
    const u = (t - ts) / 0.36 + 0.55;    // 0..1 across the kick, 0.55 at the bottom
    if (u <= 0 || u >= 1) continue;
    d += u < 0.4  ? -0.3 * ss(u / 0.4)
       : u < 0.55 ? -0.3 + 1.3 * ss((u - 0.4) / 0.15)
       :             1 - ss((u - 0.55) / 0.45);
  }
  let a = 0;
  if (t > KICK_CATCH) {
    const k = t - KICK_CATCH;
    a = 0.14 * Math.exp(-k / 0.22) + 0.04 * Math.max(0, 1 - k / (KICK_END_S - KICK_CATCH));
  }
  return { rider: d * 0.34, squat: Math.max(0, d) * 0.08, sx: a * kickJitter(t, 1), sy: a * 0.7 * kickJitter(t, 7) };
}
// Value noise in -1..1 at 38 Hz: a fresh random offset every 26 ms, slid
// between, so the bike judders rather than vibrating like a tuning fork.
function kickJitter(t, seed) {
  const h = (n) => {
    let x = Math.imul((n + seed * 7919) | 0, 0x9E3779B1);
    x ^= x >>> 15; x = Math.imul(x, 0x85EBCA6B); x ^= x >>> 13;
    return (x >>> 0) / 2147483648 - 1;
  };
  const f = t * 38, i = Math.floor(f);
  return h(i) + (h(i + 1) - h(i)) * (f - i);
}

// The Intimidate Mask (items.cfg 33, ghosts.js GHOST_WARD_ITEM), worn: the map
// shows it on the wearer's face. It is the item's own badge (item-icons.js),
// rasterised at exactly the size it is drawn, so it stays the same pixel art
// as the pack's, its eye holes over the portrait's eyes (every *Pawn.jpg has
// the eyes on the circle's centre line), clipped to the circle. One canvas per
// pixel size; the map only ever wants a few.
const MASK_K      = 1.6;              // the badge's 32-unit grid, in portrait radii
const MASK_EYES_Y = 14 / 32;          // the badge's eye holes, down its grid
const _maskSprites = new Map();       // px -> canvas
function maskSprite(px) {
  let c = _maskSprites.get(px);
  if (c) return c;
  if (typeof ItemIcons === 'undefined' || px < 8) return null;
  if (_maskSprites.size > 24) _maskSprites.clear();
  c = document.createElement('canvas');
  c.width = c.height = px;
  const g = c.getContext('2d');
  const im = g.createImageData(px, px);
  im.data.set(ItemIcons.rgba(GHOST_WARD_ITEM, px));
  g.putImageData(im, 0, 0);
  _maskSprites.set(px, c);
  return c;
}
function drawMaskOn(ctx, px0, py0, r) {
  const px = Math.round(r * MASK_K), spr = maskSprite(px);
  if (!spr) return;
  ctx.save();
  ctx.beginPath();
  ctx.arc(px0, py0, r, 0, Math.PI * 2);
  ctx.clip();
  ctx.imageSmoothingEnabled = false;
  // A dark wash round it first, so the face behind does not read through the
  // mask's edge and the wearer looks covered, not decorated.
  ctx.fillStyle = 'rgba(0,0,0,0.28)';
  ctx.beginPath();
  ctx.ellipse(px0, py0 + r * 0.12, r * 0.56, r * 0.72, 0, 0, Math.PI * 2);
  ctx.fill();
  ctx.drawImage(spr, Math.round(px0 - px / 2), Math.round(py0 - px * MASK_EYES_Y));
  ctx.restore();
}

/**
 * Draw character/player icon on the hex grid: the portrait, riding the
 * Motorbike when one is equipped and running (the bare portrait over a
 * ground shadow otherwise, or while the bike sheet loads), the call sign
 * above and the score below.
 * @param {CanvasRenderingContext2D} ctx - Canvas context
 * @param {number} cx - Center X coordinate
 * @param {number} cy - Center Y coordinate
 * @param {number} hexSz - Hex size in pixels
 * @param {object} opts - { color, label, isMe, nm, arch, sc, ride, face } --
 *   ride: how much of the bike is there, 0 (on foot) .. 1 (riding); in
 *   between, the bike is fading and the rider stepping off or back on;
 *   face: +1 rides right (as painted), -1 left; kick: seconds into a
 *   kick-start (kickPose()), or null; mask: wearing the Intimidate Mask
 *   (drawn over the face)
 * @returns {{x: number, y: number}|null} where the bike's rear tyre meets the
 *   ground, screen px, or null when there is no bike under the rider. The
 *   tailpipe's mouth is left in drawCharIcon.exhaust, null likewise.
 */
function drawCharIcon(ctx, cx, cy, hexSz, { color, label, isMe, nm, arch, sc, ride = 0, face = 1, kick = null, mask = false } = {}) {
  const scale      = hexSz * ICON_SIZE_SCALE;
  const r          = Math.max(10, hexSz * 0.28);   // portrait circle radius
  let   portraitCX = cx;
  let   portraitCY = cy - scale * 0.15;            // circle center, slightly above hex centre
  let   bottomY    = portraitCY + r;               // lowest point of the pawn
  let   rearTyre   = null;

  const bike = ride > 0 ? bikeSprite() : null;
  const e    = bike ? ride * ride * (3 - 2 * ride) : 0;   // eased: 0 standing .. 1 in the saddle
  drawCharIcon.exhaust = null;
  if (bike) {
    // Rider-plus-bike is centred on the hex, so the saddle sits up and back
    // from the centre, and swaps sides when the bike is mirrored.
    const R     = BIKE_RIDER;
    const k     = r / R.r;                         // screen px per cell px
    const midX  = (Math.min(R.x - R.r, BIKE_ART.left) + Math.max(R.x + R.r, BIKE_ART.right))  / 2;
    const midY  = (Math.min(R.y - R.r, BIKE_ART.top)  + Math.max(R.y + R.r, BIKE_ART.bottom)) / 2;
    const seatX = cx - (midX - R.x) * k * face;
    const seatY = cy - (midY - R.y) * k;
    // A kick-start moves the bike on its springs and shakes it once it
    // catches; the rider rides that and stamps on top of it.
    const kp    = kick !== null ? kickPose(kick) : null;
    const bikeX = seatX + (kp ? kp.sx * r : 0);
    const bikeY = seatY + (kp ? (kp.squat + kp.sy) * r : 0);
    ctx.save();
    ctx.globalAlpha = e;
    ctx.translate(bikeX, bikeY);
    if (face < 0) ctx.scale(-1, 1);
    drawAtlasCell(ctx, bike.page, bike.sx, bike.sy, bike.s, bike.s,
                  -BIKE_RIDER.x * k, -BIKE_RIDER.y * k, bike.s * k, bike.s * k);
    ctx.restore();
    // The rider slides between the saddle and where a walker stands, so a
    // bike fading away sets them down on the hex.
    portraitCX += (bikeX - portraitCX) * e;
    portraitCY += (seatY + (kp ? (kp.rider + kp.sy) * r : 0) - portraitCY) * e;
    bottomY    += (seatY + (BIKE_ART.bottom - R.y) * k - bottomY) * e;
    if (e > 0.5) rearTyre = { x: bikeX + (BIKE_ART.rearX - R.x) * k * face,
                              y: bikeY + (BIKE_ART.rearY - R.y) * k };
    drawCharIcon.exhaust = { x: bikeX + (BIKE_ART.exhX - R.x) * k * face,
                             y: bikeY + (BIKE_ART.exhY - R.y) * k };
  }
  // Where the portrait went, for a ghost riding this survivor (ghosts.js).
  drawCharIcon.portrait = { x: portraitCX, y: portraitCY, r };
  if (e < 1) {
    // Ground shadow — fuzzy ellipse beneath the circle. The bike brings its
    // own painted one, so this one comes up as the bike fades.
    ctx.save();
    ctx.globalAlpha = 1 - e;
    ctx.filter = 'blur(3px)';
    ctx.beginPath();
    ctx.ellipse(cx, cy + r * 0.85, r * 0.65, r * 0.18, 0, 0, Math.PI * 2);
    ctx.fillStyle = 'rgba(0,0,0,0.45)';
    ctx.fill();
    ctx.restore();
  }

  // Portrait circle (clipped image, or fallback solid colour + number)
  const img = pawnImgs[arch];
  if (img?.loaded) {
    ctx.save();
    ctx.beginPath();
    ctx.arc(portraitCX, portraitCY, r, 0, Math.PI * 2);
    ctx.clip();
    ctx.drawImage(img, portraitCX - r, portraitCY - r, r * 2, r * 2);
    ctx.restore();
  } else {
    ctx.beginPath();
    ctx.arc(portraitCX, portraitCY, r, 0, Math.PI * 2);
    ctx.fillStyle = color;
    ctx.fill();
    ctx.save();
    ctx.fillStyle    = '#000';
    ctx.font         = `bold ${Math.max(7, Math.round(r * 0.9))}px monospace`;
    ctx.textAlign    = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText(label, portraitCX, portraitCY + 0.5);
    ctx.restore();
  }
  if (mask) drawMaskOn(ctx, portraitCX, portraitCY, r);

  // Coloured outline — archetype ring (all players)
  const outlineW = Math.max(1.5, r * 0.09);
  ctx.beginPath();
  ctx.arc(portraitCX, portraitCY, r, 0, Math.PI * 2);
  ctx.strokeStyle = color;
  ctx.lineWidth   = outlineW;
  ctx.stroke();

  // Current player: brighter/thicker second ring just outside
  if (isMe) {
    ctx.beginPath();
    ctx.arc(portraitCX, portraitCY, r + outlineW + 1, 0, Math.PI * 2);
    ctx.strokeStyle = color;
    ctx.lineWidth   = Math.max(2, outlineW * 0.7);
    ctx.globalAlpha = 0.7;
    ctx.stroke();
    ctx.globalAlpha = 1;
  }

  const nameSz = Math.max(8, Math.round(hexSz * 0.21));
  // Call sign above circle
  if (nm) {
    const tag  = nm.substring(0, 8).toUpperCase();
    const topY = portraitCY - r - 4;
    ctx.save();
    ctx.font          = `${nameSz}px 'Courier New', monospace`;
    ctx.textAlign     = 'center';
    ctx.textBaseline  = 'bottom';
    ctx.fillStyle     = '#000';
    ctx.letterSpacing = '1px';
    ctx.fillText(tag, portraitCX, topY);
    ctx.restore();
  }

  // Score below the pawn -- under the circle, or under the bike's wheels
  if (sc !== undefined && sc !== null) {
    const scoreStr = String(sc);
    const botY     = bottomY + nameSz + 6 * (1 - e);
    ctx.save();
    ctx.font          = `${nameSz}px 'Courier New', monospace`;
    ctx.textAlign     = 'center';
    ctx.textBaseline  = 'bottom';
    ctx.fillStyle     = '#000';
    ctx.letterSpacing = '1px';
    ctx.fillText(scoreStr, cx, botY);
    ctx.restore();
  }
  return rearTyre;
}

// ── Time-of-day clock ────────────────────────────────────────────
const TIME_PHASES = [
  { name:'FIRST LIGHT', icon:'☀',      r:255, g:180, b:100, a:0.03 },
  { name:'HIGH WATCH',  icon:'☀',      r:255, g:220, b:150, a:0.01 },
  { name:'NOON BURN',   icon:'☀',      r:255, g:240, b:200, a:0 },
  { name:'LOW SUN',     icon:'🌇', r:255, g:160, b: 60, a:0.06 },
  { name:'DUST HOUR',   icon:'🌆', r:210, g: 90, b: 20, a:0.14 },
  { name:'DARK WATCH',  icon:'🌑', r: 15, g:  8, b: 40, a:0.72 },
];
function getTimePhase(apVal) {
  const _ap = apVal === undefined ? uiAP.val : apVal;
  if (myId >= 0 && maxAP > 0) {
    const f      = Math.max(0, Math.min(1, 1 - _ap / maxAP));
    const scaled = f * (TIME_PHASES.length - 1);
    const i      = Math.floor(scaled);
    const t      = scaled - i;
    const p0     = TIME_PHASES[Math.min(i, TIME_PHASES.length - 1)];
    const p1     = TIME_PHASES[Math.min(i + 1, TIME_PHASES.length - 1)];
    return {
      icon: p0.icon, name: p0.name,
      r: Math.round(p0.r + t * (p1.r - p0.r)),
      g: Math.round(p0.g + t * (p1.g - p0.g)),
      b: Math.round(p0.b + t * (p1.b - p0.b)),
      a: p0.a + t * (p1.a - p0.a)
    };
  }
  return TIME_PHASES[0];
}

// The sun on the survivor's own clock, for ground-fx.js. pos runs along
// TIME_PHASES, 0 (first light) .. 5 (dark watch). day: is there direct sun
// at all (gone by DARK WATCH, and held back while the dawn fade lifts).
// noon / low: how close to NOON BURN / LOW SUN, 0..1 -- heat shimmer peaks
// at the one, glass glints at the other.
function sunState() {
  const f   = (myId >= 0 && maxAP > 0) ? Math.max(0, Math.min(1, 1 - displayAP / maxAP)) : 0;
  const pos = f * (TIME_PHASES.length - 1);
  const bump = (c, w) => { const t = Math.max(0, 1 - Math.abs(pos - c) / w); return t * t * (3 - 2 * t); };
  const day = Math.max(0, Math.min(1, (4.9 - pos) / 1.3)) * (1 - Math.min(1, nightFade));
  return { pos, day, noon: bump(2, 1.15), low: bump(3.2, 1.1) };
}

// ── Ash particle system (Pass 3) ────────────────────────────────
const ashParticles = (typeof AshParticleSystem === 'undefined')
  ? null : new AshParticleSystem({
    maxAlpha:         0.52,
    driftSpeed:       0.04,
    wobbleAmp:        8,
    wobbleFreq:       0.0007,
    maxDistanceHexes: 3,
    countPerTerrain:  2,
    radiusMin:        1.5,
    radiusMax:        3,
  });

// ── Render helpers ──────────────────────────────────────────────

function lerpPlayerPositions() {
  for (let i = 0; i < MAX_PLAYERS; i++) {
    const p = players[i];
    renderPos[i].dq = renderPos[i].dr = 0;
    if (!p.on) { renderPos[i].q = p.q; renderPos[i].r = p.r; continue; }
    // Where this player sits on the board WE are looking at. null means they
    // are on the other one; leave their marker where it was rather than
    // dragging it somewhere meaningless (renderCharacters skips them anyway).
    const v = playerViewPos(i);
    if (!v) { renderPos[i].board = -1; continue; }
    // First frame in view on this board -- after they crossed, or we did:
    // snap. Lerping from the other board's coordinates slid the marker (and,
    // for us, the whole camera) across rock that isn't there on every descent,
    // because tun_in lands before the state broadcast that carries tq/tr.
    if (renderPos[i].board !== myDepth) {
      renderPos[i].q = v.q; renderPos[i].r = v.r; renderPos[i].board = myDepth;
      continue;
    }
    let tq = v.q, tr = v.r;
    // Only the surface wraps. Underground the board is walled, so the
    // shortest-path unwrapping below would be wrong (and could push the
    // marker off-board entirely).
    if (boardWraps()) {
      while (tq - renderPos[i].q >  MAP_COLS / 2) tq -= MAP_COLS;
      while (renderPos[i].q - tq >  MAP_COLS / 2) tq += MAP_COLS;
      while (tr - renderPos[i].r >  MAP_ROWS / 2) tr -= MAP_ROWS;
      while (renderPos[i].r - tr >  MAP_ROWS / 2) tr += MAP_ROWS;
    }
    // The bike turns to the way the pawn is heading across the screen (x is
    // 1.5*q). A move straight up or down the column keeps the last facing.
    if (Math.abs(tq - renderPos[i].q) > 0.25) renderPos[i].face = Math.sign(tq - renderPos[i].q);
    renderPos[i].dq = (tq - renderPos[i].q) * LERP_RATE;
    renderPos[i].dr = (tr - renderPos[i].r) * LERP_RATE;
    renderPos[i].q += renderPos[i].dq;
    renderPos[i].r += renderPos[i].dr;
  }
}

function buildCamera() {
  const meRp  = myId >= 0 ? renderPos[myId] : { q: 0, r: 0 };
  // meAct is the authoritative hex the vision falloff measures from, so it
  // must be the position on the board being drawn -- underground that is
  // tq/tr, not the surface hatch q/r is pinned to.
  const meAct = (myId >= 0 ? playerViewPos(myId) : null) ??
                (myId >= 0 ? players[myId] : { q: 0, r: 0 });
  const cp    = hexToPixel(meRp.q, meRp.r, HEX_SZ);
  // Whole-view quake shake — applied to the shared camera offset so every
  // layer (terrain, grid, characters, ...) trembles together, not just the
  // fault-line hexes themselves.
  // Debris adds its own: the breakup's boom on every screen, a landing's
  // jolt near it. Not depth-gated either -- you feel it in the tunnels.
  const shake = quakeField ? quakeField.peakEnvelope() : 0;
  const shakeMag = Math.max(shake * 7, debrisField ? debrisField.peakShake(weatherNow, meRp) : 0);
  const shakeX = shakeMag > 0 ? (Math.random() - 0.5) * shakeMag : 0;
  const shakeY = shakeMag > 0 ? (Math.random() - 0.5) * shakeMag : 0;
  return {
    meRp,
    meAct,
    ox:      cssWidth  / 2 - cp.x + shakeX,
    oy:      cssHeight / 2 - cp.y + shakeY,
    centreQ: Math.round(meRp.q),
    centreR: Math.round(meRp.r),
    viewQ:   Math.ceil(cssWidth  / (HEX_SZ * 1.5)) + 2,
    viewR:   Math.ceil(cssHeight / (HEX_SZ * SQRT3)) + 2,
  };
}

function drawRiverRipples(cx, cy) {
  const rt = performance.now() / 1000;
  ctx.save();
  ctx.lineWidth = 1;
  for (let w = 0; w < RIVER_RIPPLE_COUNT; w++) {
    const phase = (rt * RIVER_RIPPLE_SPEED + w * RIVER_RIPPLE_SPACING) % 1;
    const scale = 0.25 + phase * 0.55;
    const alpha = 0.18 * (1 - phase);
    ctx.strokeStyle = `rgba(30,70,90,${alpha.toFixed(3)})`;
    ctx.beginPath();
    ctx.ellipse(cx, cy, HEX_SZ * scale * RIVER_RIPPLE_W_SCALE, HEX_SZ * scale * RIVER_RIPPLE_H_SCALE, 0, 0, Math.PI * 2);
    ctx.stroke();
  }
  ctx.restore();
}

// Footprints and tire tracks: trails of small prints and ruts across the hex,
// pointing the way their maker went, one sole per seat (trail-field.js).
function drawTrails(cx, cy, cell, mapQ, mapR) {
  if (trailField && (cell.footprints || cell.tireTrack)) trailField.drawHex(ctx, cx, cy, cell, mapQ, mapR, HEX_SZ);
}

// A booby trap you got back out of (traps.hpp) -- the server only ever sets
// cell.trap for the survivor who escaped it. Top-RIGHT at the rain glyph's
// size: GLYPH.RAIN owns the top-left (drawCellOverlays), and a storm is
// exactly when you least want this hidden. The dark copy a pixel down-right
// keeps it legible on pale ground and under the explored-memory veil.
const TRAP_MARK_COLOR = '#FF5A36';
function drawTrapMark(cx, cy, alpha = 1) {
  const sz = Math.max(8, Math.round(HEX_SZ * 0.28));
  const x  = cx + HEX_SZ * 0.48 - sz;
  const y  = cy - HEX_SZ * 0.48;
  drawGlyph(ctx, GLYPH.TRAP, x + 1, y + 1, sz, '#000000', 0.7 * alpha);
  drawGlyph(ctx, GLYPH.TRAP, x, y, sz, TRAP_MARK_COLOR, alpha);
}

function drawShelterIcon(cx, cy, cell, mapQ, mapR) {
  const sp = shelterSprite(cell.shelter, mapQ, mapR);
  if (sp) {
    const sz = HEX_SZ * 0.9;
    if (sp.img) ctx.drawImage(sp.img, cx - sz / 2, cy - sz / 2, sz, sz);
    else drawAtlasCell(ctx, sp.page, sp.sx, sp.sy, sp.s, sp.s, cx - sz / 2, cy - sz / 2, sz, sz);
  } else {
    // Upper-right corner of the hex; improved shelter = hut in steel blue, basic = tan tent
    const sz = Math.max(12, Math.round(HEX_SZ * 0.5));
    drawGlyph(ctx, cell.shelter === 2 ? GLYPH.HUT : GLYPH.TENT,
              cx + HEX_SZ * 0.35 - sz, cy - HEX_SZ * 0.35, sz,
              cell.shelter === 2 ? '#7EC8E3' : '#D4A574');
  }
}

// Storm clump darkening — only hexes the moving squall line currently
// covers go dark; deeper into a clump's core (and worse the phase) means
// darker. Untouched hexes stay fully lit even while it's raining nearby.
// Rain storm gets a neon-blue tint on top of the dark fill; chem storm
// (phase 3) reuses the exact same clump mechanic with a radioactive-green
// tint instead, fog (phase 4) reuses it again with its own slow travel
// speed and a steep "pop" onset curve (see popIn in STORM_PHASE_CFG), and
// mist (phase 5) reuses it once more with no tintColor at all and darkMax
// near 1 — but mist alone renders as a soft radial wash (see cfg.soft
// below) instead of a hex-clipped flat fill, so covered patches blend into
// one fuzzy blob instead of a mosaic of crisp hexagon tiles.
//
// Deliberately NOT gated on fog of war, unlike everything else drawn per
// hex. Fog of war hides *information* — what terrain, what resources, what
// is standing there. Rain falling on ground you can't identify is not
// information, and gating it on visibility was self-defeating: the weather
// subtracts WEATHER_VIS_PENALTY from vision (hex-map.hpp playerVisParams),
// which squeezes the player hard in exactly the phases with the best
// effects — so storm/chem/strangle-fog had at most one anchor hex on
// screen, no particles most frames, and chem's arc lightning (needs 2+
// anchors, see LightningSystem.maybeArc) could never fire at all. Chem has
// since been eased (3, down from 5); storm was tried at 2 and put back to 3
// because it showed too much ground. The gating stays wrong on principle,
// and strangle fog still reaches visR 0.
// stormIntensityAt() is pure (mapQ, mapR, phase, now), so it works on a hex
// the client knows nothing about.
//
// Returns the 0..1 intensity it drew at (0 = nothing drawn), which
// drawCellOverlays uses to gate the raindrop glyph.
function drawStormWash(cx, cy, mapQ, mapR) {
  // The sky is on the surface board only. Underground this would paint the
  // storm field's surface coordinates onto tunnel cells that happen to share
  // them -- and feed stormyHexesThisFrame, which is where rain, fog and
  // lightning take their anchors from.
  if (myDepth) return 0;
  const cfg = STORM_PHASE_CFG[weatherPhase];
  if (!cfg) return 0;   // phase 0 (clear) has no entry
  const intensity = stormIntensityAt(mapQ, mapR, weatherPhase, weatherNow);
  if (intensity <= 0.04) return 0;
  if (cfg.soft) {
    // Radius extends well past this hex's own edge so neighboring
    // covered hexes' gradients overlap and merge — no hard hexagon
    // boundary anywhere, unlike the clip+fillRect path below. A second
    // wash (tintRGB/tintAlpha) layers the same way as the flat path's
    // tintColor, for phases like Strangle Fog that need both a base
    // wash and a colored one, not just a single flat color like mist's.
    const r = HEX_SZ * 1.9;
    const drawWash = (rgb, alpha) => {
      const g = ctx.createRadialGradient(cx, cy, 0, cx, cy, r);
      g.addColorStop(0,    `rgba(${rgb},${alpha})`);
      g.addColorStop(0.55, `rgba(${rgb},${alpha * 0.75})`);
      g.addColorStop(1,    `rgba(${rgb},0)`);
      ctx.fillStyle = g;
      ctx.beginPath();
      ctx.arc(cx, cy, r, 0, Math.PI * 2);
      ctx.fill();
    };
    ctx.save();
    drawWash(cfg.softRGB, intensity * cfg.darkMax);
    if (cfg.tintRGB) drawWash(cfg.tintRGB, intensity * cfg.tintAlpha);
    ctx.restore();
  } else {
    const clipR = HEX_SZ + STORM_WASH_BLEED;
    ctx.save();
    drawHexPath(ctx, cx, cy, clipR);
    ctx.clip();
    ctx.globalAlpha = intensity * cfg.darkMax;
    ctx.fillStyle   = cfg.baseColor;
    ctx.fillRect(cx - clipR, cy - clipR, clipR * 2, clipR * 2);
    if (cfg.tintColor) {
      ctx.globalAlpha = intensity * cfg.tintAlpha;
      ctx.fillStyle   = cfg.tintColor;
      ctx.fillRect(cx - clipR, cy - clipR, clipR * 2, clipR * 2);
    }
    ctx.restore();
  }
  stormyHexesThisFrame.push({ x: cx, y: cy, spread: HEX_SZ, intensity });
  return intensity;
}

function drawCellOverlays(cx, cy, cell, mapQ, mapR) {
  if (cell.resource > 0) {
    const fa = cell.resource === 2 ? forageSprite(mapQ, mapR) : null;
    if (fa) {
      const sz = HEX_SZ * 0.45;
      if (fa.img) ctx.drawImage(fa.img, cx - sz / 2, cy - sz / 2, sz, sz);
      else drawAtlasCell(ctx, fa.page, fa.sx, fa.sy, fa.s, fa.s, cx - sz / 2, cy - sz / 2, sz, sz);
    } else {
      drawResourceIcon(ctx, cx, cy, HEX_SZ, cell.resource);
    }
  }

  if (cell.shelter) drawShelterIcon(cx, cy, cell, mapQ, mapR);

  // Storm wash + particle anchor. Drawn here for known hexes so it layers
  // terrain art -> weather -> fire; fogged hexes get the same wash from
  // renderHexTerrain's else branch instead (see drawStormWash).
  const stormIntensity = drawStormWash(cx, cy, mapQ, mapR);
  // Only rain/storm get the little raindrop glyph — chem gets its
  // radioactive pulses instead and fog/mist get their own particle
  // treatment (or none, for mist), neither of which reads as rain.
  // Unlike the wash, this one stays known-hexes-only: it's a readability
  // marker on a hex you can actually read, not atmosphere.
  if ((weatherPhase === 1 || weatherPhase === 2) && stormIntensity > 0.3) {
    drawGlyph(ctx, GLYPH.RAIN, cx - HEX_SZ * 0.48, cy - HEX_SZ * 0.48,
              Math.max(8, Math.round(HEX_SZ * 0.28)), '#FFF', 0.55 + 0.3 * stormIntensity);
  }

  // Fire — layered on top of weather darkening so it stays visible even
  // during a storm. Two passes, in this order for a reason:
  //   1. CHAR: burning ground is *dark*. This used to be a flat orange wash,
  //      which brightened the whole hex uniformly and flattened it; darkening
  //      first is what gives the additive firelight above something to read
  //      against, and it also pre-stains the hex toward the Ash Dunes it
  //      becomes when the fire burns out (see world-system.hpp).
  //   2. EMBER BED: additive and flickering, so the hex breathes instead of
  //      sitting at one fixed alpha. Phase is per-hex (fireHexPhase, shared
  //      with the particle system) so a fire spreading across several hexes
  //      doesn't pulse in lockstep — that synchrony reads as one animated
  //      overlay rather than as several separate fires.
  // The fire itself is the flame/ember/smoke particles emitFire() spawns over
  // the anchor collected below — several separate seats scattered across the
  // hex, not one plume at its centre, since this is a top-down view of an area
  // alight (see fireSeats in weather-particle-system.js).
  // Surface only: the fire field is keyed by surface q/r, so underground it
  // would set tunnel cells alight that merely share a burning hex's numbers.
  if (fireField && !myDepth) {
    const fireIntensity = fireField.intensityAt(mapQ, mapR);
    if (fireIntensity > 0) {
      const BED_FILL = ['', '#C8400E', '#FF7A1E', '#FFC864'];
      const ph = fireHexPhase(mapQ, mapR);
      const ft = weatherNow * 0.001;
      // Three incommensurate rates (~0.8 / 2 / 4.7 Hz) — a real fire's light
      // is not periodic, and a single sine is immediately readable as fake.
      const flick = 0.70
        + 0.18 * Math.sin(ft * 5.1  + ph)
        + 0.09 * Math.sin(ft * 12.8 + ph * 1.7)
        + 0.05 * Math.sin(ft * 29.5 + ph * 2.9);
      ctx.save();
      drawHexPath(ctx, cx, cy, HEX_SZ);
      ctx.clip();
      ctx.globalAlpha = 0.26 + fireIntensity * 0.07;
      ctx.fillStyle   = '#140A04';
      ctx.fillRect(cx - HEX_SZ, cy - HEX_SZ, HEX_SZ * 2, HEX_SZ * 2);
      ctx.globalCompositeOperation = 'lighter';
      ctx.globalAlpha = Math.max(0, (0.13 + fireIntensity * 0.07) * flick);
      ctx.fillStyle   = BED_FILL[fireIntensity] ?? '#FF7A1E';
      ctx.fillRect(cx - HEX_SZ, cy - HEX_SZ, HEX_SZ * 2, HEX_SZ * 2);
      ctx.restore();
      fireHexesThisFrame.push({ x: cx, y: cy, spread: HEX_SZ, intensity: fireIntensity, q: mapQ, r: mapR });
    }
  }

  // The Understory (eco-field.js): scars, veins, fruiting bodies and the
  // daisies. Over weather and fire -- a vein under a storm is still a vein,
  // and a burning patch is the fire's to show -- and under the trap mark.
  // Surface only, like the fire field: the grid is keyed by surface q/r.
  if (ecoField && !myDepth) ecoField.drawHex(ctx, cx, cy, mapQ, mapR, HEX_SZ, weatherNow, players, renderPos);

  // Last, over weather and fire alike: of everything on this hex, the trap
  // is the one thing that must never be washed out.
  if (cell.trap) drawTrapMark(cx, cy);
}

function applyHexFill(cell, dist, visible, surveyed, vr, remembered) {
  if (visible || surveyed) {
    ctx.globalAlpha = 1;
    ctx.fillStyle   = TERRAIN[cell.terrain]?.fill || '#2A2010';
  } else if (remembered) {
    // Base coat only — renderMemoryHex draws the art over this and then
    // veils the lot, so the fill just stops fog showing through gaps in art.
    ctx.globalAlpha = 1;
    ctx.fillStyle   = TERRAIN[remembered.terrain]?.fill || '#2A2010';
  } else {
    // Ring 0 is the first hidden ring; everything at or past FOG_FADE_RINGS is
    // the flat void. Clamped low as well as high: a cell can be null inside vr
    // if a vis disk ever arrives short, and a negative index would hand
    // fillStyle an undefined and silently keep the previous colour.
    ctx.globalAlpha = 1;
    ctx.fillStyle   = FOG_RING_FILL[Math.min(Math.max(dist - vr - 1, 0), FOG_FADE_RINGS)];
  }
}

// ghost: the sight-fade veil alpha this hex gets once its content is down
// (0 = none). The veil is hex-shaped, so it can't reach the part of a tile
// that stands up into the hex behind; that part is ghosted by the same amount
// instead, and a peak at the edge of sight fades out with its own hex.
function renderHexContent(cx, cy, cell, mapQ, mapR, surveyed, ghost = 0) {
  ctx.globalAlpha = 1;
  // Underground the art follows the cell's open sides (tunnelTile).
  const tile = (myDepth && tunnelTile(cell)) || terrainTile(cell.terrain, cell.variant, mapQ, mapR);
  if (tile) {
    if (ghost > 0 && tile.diorama) drawTileSplit(tile, cx, cy, 1 - ghost);
    else if (tile.diorama || tile.tunnel) drawTerrainTile(ctx, tile, cx, cy, HEX_SZ);
    else drawTileInHex(tile, cx, cy);
    if (tile.diorama || tile.tunnel) tiledHexes.add(`${mapQ}_${mapR}`);
  } else {
    if (cell.terrain !== 11) drawTerrainIcon(ctx, cx, cy, HEX_SZ, cell.terrain, cell.resource > 0);
    if (cell.terrain === 11) drawRiverRipples(cx, cy);
  }
  ctx.globalAlpha = 1;
  if (!myDepth) drawHexTint(cx, cy, cell.terrain, mapQ, mapR);
  drawTrails(cx, cy, cell, mapQ, mapR);
  // A brown spot somebody with the Dshingus left here (dshingus.js). Beside
  // the footprints, so it is seen exactly where they are.
  if (!myDepth && typeof dshDrawHexSpot === 'function') dshDrawHexSpot(ctx, cx, cy, mapQ, mapR);
  drawCellOverlays(cx, cy, cell, mapQ, mapR);
  if (groundFx && !myDepth && !surveyed) groundFx.collect(cx, cy, cell, mapQ, mapR, tile, ghost);
}

// Ground you have seen and walked away from. Terrain and shelter only: no
// resources, no footprints, no tire tracks, no fire — those are all things
// that change while your back is turned, and drawing a remembered one is
// worse than drawing nothing. No quake jitter either; you are recalling this
// hex, not standing on it.
// Remembered ground keeps to its own hex: under a 90% veil an overhang would
// be a ghost of a ghost, and a hex-shaped veil could not cover it anyway.
function renderMemoryHex(cx, cy, cell, mapQ, mapR) {
  const tile = (myDepth && tunnelTile(cell)) || terrainTile(cell.terrain, cell.variant, mapQ, mapR);
  if (tile?.tunnel) {
    drawTerrainTile(ctx, tile, cx, cy, HEX_SZ);
  } else if (tile && !tile.diorama) {
    drawTileInHex(tile, cx, cy);
  } else if (tile) {
    drawTileSplit(tile, cx, cy, 0, true);
    tiledHexes.add(`${mapQ}_${mapR}`);
  } else if (cell.terrain !== 11) {
    drawTerrainIcon(ctx, cx, cy, HEX_SZ, cell.terrain, false);
  }
  if (!myDepth) drawHexTint(cx, cy, cell.terrain, mapQ, mapR);   // as it was when seen
  if (cell.shelter) drawShelterIcon(cx, cy, cell, mapQ, mapR);
  if (groundFx && !myDepth) groundFx.noteRemembered(cx, cy, cell.terrain, mapQ, mapR);
  drawHexPath(ctx, cx, cy, HEX_SZ);
  ctx.fillStyle = EXPLORED_VEIL_FILL[weatherPhase] || EXPLORED_VEIL.fill;
  ctx.fill();
  // Over the veil, not under it: a trap you escaped is the one remembered
  // thing that should still read at a glance (docs/trap-system-spec.md).
  if (cell.trap) drawTrapMark(cx, cy, 0.85);
}

// ── Per-hex tint ──────────────────────────────────────────────────
// Every surface hex gets a faint wash of its own, keyed to its map position,
// so a field of one terrain stops reading as one stamp repeated. One
// low-alpha fill over the tile -- no clip needed, the fill is the hex --
// under trails, weather and the sight veil. Nine steps from a touch darker
// to a touch lighter; at most HEX_TINT_DARK / HEX_TINT_LIGHT, barely there
// on purpose. Ash Dunes and Nuke Crater stay dead grey (the Amber Dusk
// rule, docs/hex-tile-art.md "Palette") and water never warms.
const HEX_TINT_DARK  = 0.05;
const HEX_TINT_LIGHT = 0.03;
const HEX_TINT_STEPS = 4;
const HEX_TINT_RGB = {          // [darker, lighter]
  warm:    ['34,20,8', '255,196,120'],
  cool:    ['8,18,28', '200,220,235'],
  neutral: ['0,0,0',   '240,236,228'],
};
const HEX_TINT_FILLS = Object.fromEntries(Object.entries(HEX_TINT_RGB).map(([fam, [dk, lt]]) => {
  const fills = [];
  for (let s = -HEX_TINT_STEPS; s <= HEX_TINT_STEPS; s++) {
    const a = Math.abs(s) / HEX_TINT_STEPS * (s < 0 ? HEX_TINT_DARK : HEX_TINT_LIGHT);
    fills.push(s ? `rgba(${s < 0 ? dk : lt},${a.toFixed(4)})` : null);
  }
  return [fam, fills];
}));
const HEX_TINT_FAMS  = ['warm', 'warm', 'cool', 'neutral'];
const HEX_TINT_WET   = ['cool', 'neutral'];
const HEX_TINT_GREY  = new Set([1, 10]);      // Ash Dunes, Nuke Crater
const HEX_TINT_WATER = new Set([3, 5, 11]);   // Marsh, Flooded District, River Channel

function drawHexTint(cx, cy, terrain, q, r) {
  let h = Math.imul(q | 0, 374761393) ^ Math.imul(r | 0, 668265263);
  h = Math.imul(h ^ (h >>> 13), 1274126177);
  h = (h ^ (h >>> 16)) >>> 0;
  const fam = HEX_TINT_GREY.has(terrain) ? 'neutral'
            : HEX_TINT_WATER.has(terrain) ? HEX_TINT_WET[(h >>> 8) % HEX_TINT_WET.length]
            : HEX_TINT_FAMS[(h >>> 8) % HEX_TINT_FAMS.length];
  const fill = HEX_TINT_FILLS[fam][h % (2 * HEX_TINT_STEPS + 1)];
  if (!fill) return;
  drawHexPath(ctx, cx, cy, HEX_SZ);
  ctx.fillStyle = fill;
  ctx.fill();
}

// A tile masked to its own hex. The sheet tiles carry bleed past the rim (and
// some art -- Glass Fields' crystals -- runs well over it); unmasked, that
// spilled onto the neighbours and whichever hex drew later won the seam.
// Clipped exactly on the edge, two neighbours meet in one antialiased pixel
// that renderGridLines() covers with the divider.
function drawTileInHex(tile, cx, cy) {
  ctx.save();
  drawHexPath(ctx, cx, cy, HEX_SZ);
  ctx.clip();
  drawTerrainTile(ctx, tile, cx, cy, HEX_SZ);
  ctx.restore();
}

// An atlas tile drawn in two parts: the hex itself solid, and the overhang
// above it at `overAlpha` (hexOnly: no overhang at all). Clipping the
// overhang to "tile box minus hex" is an even-odd clip on one path.
function drawTileSplit(tile, cx, cy, overAlpha, hexOnly = false) {
  drawTileInHex(tile, cx, cy);
  if (hexOnly || overAlpha <= 0.02) return;
  const b = tileBox(cx, cy, HEX_SZ);
  ctx.save();
  ctx.beginPath();
  ctx.rect(b.x, b.y, b.w, b.h);
  for (let i = 0; i < 6; i++) {
    const a = Math.PI / 3 * i;
    const x = cx + HEX_SZ * Math.cos(a), y = cy + HEX_SZ * Math.sin(a);
    i === 0 ? ctx.moveTo(x, y) : ctx.lineTo(x, y);
  }
  ctx.closePath();
  ctx.clip('evenodd');
  ctx.globalAlpha *= overAlpha;
  drawTerrainTile(ctx, tile, cx, cy, HEX_SZ);
  ctx.restore();
}

// The radius the sight fade runs out to: live sight, or the survey ring when
// one is out past it. The ring sits one hex beyond visR, so fading only to
// visR put the darkest veil on the last ring of live sight and left the peek
// outside it brighter than the ground in between -- a dark band one ring in.
// A survey ring is ~60 keys; a reveal item's band (network-msg-items.hpp
// buildItemReveal) a few hundred at most, out to REVEAL_R_MAX. Cleared on
// every step, so walking the set per frame is still cheaper than keeping a
// radius in step with every place that clears it.
function sightEdgeR(meAct, vr) {
  let edge = vr;
  for (const key of surveyedCells) { // NOSONAR S4158 — populated in network.js
    const i = key.indexOf('_');
    const d = boardDist(meAct.q, meAct.r, +key.slice(0, i), +key.slice(i + 1));
    if (d > edge) edge = d;
  }
  return edge;
}

// ── Pass 1: Hex fills + terrain icons + resources ─────────────────
// Rows go back to front (r outer, q inner): in axial coords every neighbour
// above a hex has a smaller r, or the same r and a smaller q, so a tile that
// stands up into the hex behind always lands on top of it.
function renderHexTerrain(cam) {
  const { ox, oy, centreQ, centreR, viewQ, viewR, meAct } = cam;
  const effectiveVR = getEffectiveVR();
  const edgeVR      = sightEdgeR(meAct, effectiveVR);
  tiledHexes.clear();
  // A surface quake is felt below (see renderTunnelTremor), but its fault
  // line indexes the surface map -- so underground no per-hex jitter, just
  // a note of which open cells are in sight for the grit to fall on.
  const tunnelTremor = myDepth && quakeField ? quakeField.peakEnvelope() : 0;
  const lightNow = performance.now();
  if (myDepth) tunnelLightsTick(lightNow);
  for (let dr = -viewR; dr <= viewR; dr++) {
    for (let dq = -viewQ; dq <= viewQ; dq++) {
      const vq   = centreQ + dq;
      const vr   = centreR + dr;
      // boardNorm() wraps on the surface and bounds-checks in the
      // tunnels, where off-board is solid rock and simply not drawn.
      const _n = boardNorm(vq, vr);
      if (!_n) continue;
      const mapQ = _n.q, mapR = _n.r;

      const px = hexToPixel(vq, vr, HEX_SZ);
      const cx = px.x + ox;
      const cy = px.y + oy;

      if (cx < -HEX_SZ * 2 || cx > cssWidth  + HEX_SZ * 2) continue;
      if (cy < -HEX_SZ * 2 || cy > cssHeight + HEX_SZ * 2) continue;

      const dist     = boardDist(meAct.q, meAct.r, mapQ, mapR);
      const cell     = boardCells()[mapR][mapQ];
      // A lit tunnel cell is in sight from anywhere below -- while its tube is
      // actually giving light: a bank that has not come on yet is still dark,
      // and a tube mid-stutter blinks the corridor in and out of view.
      const light    = myDepth && cell?.lt ? tunnelLightLevel(mapQ, mapR, cell, lightNow) : 0;
      const lit      = light > 0.02;
      const visible  = (dist <= effectiveVR || lit) && cell !== null;
      // One key per hex, not one per lookup: at minimum zoom this loop runs
      // ~2000 times a frame and both sets below are keyed the same way.
      const key      = `${mapQ}_${mapR}`;
      const surveyed = !visible && cell !== null && surveyedCells.has(key); // NOSONAR S4158 — populated in network.js
      // Explored: seen once, out of sight now. gameMap still holds the cell
      // until a sync blanks it, so prefer that and fall back to the memory
      // store. Surface only — a remembered tunnel corridor you cannot see
      // into is not the same promise as a ridge remembered on the horizon —
      // except a corridor you escaped a trap in: that one you remember.
      const remembered = (!visible && !surveyed)
        ? (myDepth ? (cell?.trap ? cell : null) : (cell || memoryCells.get(key) || null))
        : null;
      // A survey ring is the edge of sight while it is out, so it takes the
      // heaviest veil and live sight inside it fades one ring more gently.
      // The edge of sight does not veil a lit cell: the light is not yours.
      const fade     = (visible && !lit) || surveyed ? sightFadeLevel(dist, edgeVR) : 0;
      if (lit) tunnelLitThisFrame.push({ x: cx, y: cy, level: light, op: cell.op | 0, terrain: cell.terrain });

      drawHexPath(ctx, cx, cy, HEX_SZ);
      applyHexFill(cell, dist, visible, surveyed, edgeVR, remembered);
      ctx.fill();
      ctx.globalAlpha = 1;

      if (visible || surveyed) {
        let ccx = cx, ccy = cy;
        if (tunnelTremor > 0 && visible && cell.terrain !== 15) tunnelTremorPixelsThisFrame.push({ x: cx, y: cy });
        const qinfo = myDepth ? null : quakeField?.cellInfo(mapQ, mapR);
        if (qinfo) {
          let pts = quakePixelsThisFrame.get(qinfo.id);
          if (!pts) { pts = []; quakePixelsThisFrame.set(qinfo.id, pts); }
          pts[qinfo.order] = { x: cx, y: cy }; // stable, unjittered — crack path anchor
          if (qinfo.converted) quakeConvertedPixelsThisFrame.push({ x: cx, y: cy });
          const mag = qinfo.env * HEX_SZ * 0.1;
          ccx += (Math.random() - 0.5) * mag;
          ccy += (Math.random() - 0.5) * mag;
        }
        renderHexContent(ccx, ccy, cell, mapQ, mapR, surveyed, fade > 0 ? SIGHT_FADE_ALPHA[fade] : 0);
        if (fade > 0) {
          // Veiled last so it covers terrain art, footprints, weather and fire
          // alike — otherwise the edge of sight would show a crisp flame on a
          // hazed hex. Unjittered cx/cy, matching the base fill: the veil is
          // the cell, not its contents. Entities and the POI outline draw in
          // later passes and stay clear on purpose — at the limit of vision
          // you can still tell *someone* is out there, just not much about
          // the ground they are standing on.
          drawHexPath(ctx, cx, cy, HEX_SZ);
          ctx.globalAlpha = SIGHT_FADE_ALPHA[fade];
          ctx.fillStyle   = SIGHT_FADE_FILL;
          ctx.fill();
          ctx.globalAlpha = 1;
        }
      } else {
        // Remembered, or genuinely unknown. Either way the squall sweeping
        // over it is still visible, so the weather no longer disappears
        // exactly when it blinds you. Unjittered cx/cy on purpose: a quake
        // shakes the ground, not the sky — and the wash goes on last so
        // weather reads the same over memory as it does over open fog.
        if (remembered) renderMemoryHex(cx, cy, remembered, mapQ, mapR);
        drawStormWash(cx, cy, mapQ, mapR);
      }
    }
  }
}

// ── Pass 1b: Hex grid lines (drawn on top of terrain PNGs) ────────
// Diorama atlas tiles bake their own edge (see tiledHexes), so this only
// outlines fog, flat-fill and flat (sheet or per-file) tile hexes.
// One black line per shared edge: every hex goes into ONE path stroked once,
// on the true edge (HEX_SZ, not inset), so the two hexes either side of an
// edge trace the same pixels and the stroke's coverage doesn't stack. Each
// hex stroked on its own, inset a pixel, drew two lines a gap apart.
function renderGridLines(cam) {
  const { ox, oy, centreQ, centreR, viewQ, viewR } = cam;
  ctx.strokeStyle = '#000';
  ctx.lineWidth   = 1;
  ctx.globalAlpha = 1;
  ctx.beginPath();
  for (let dr = -viewR; dr <= viewR; dr++) {
    for (let dq = -viewQ; dq <= viewQ; dq++) {
      const vq = centreQ + dq;
      const vr = centreR + dr;
      if (tiledHexes.size) {
        const _n = boardNorm(vq, vr);
        if (_n && tiledHexes.has(`${_n.q}_${_n.r}`)) continue;
      }
      const px = hexToPixel(vq, vr, HEX_SZ);
      const cx = px.x + ox;
      const cy = px.y + oy;
      if (cx < -HEX_SZ * 2 || cx > cssWidth  + HEX_SZ * 2) continue;
      if (cy < -HEX_SZ * 2 || cy > cssHeight + HEX_SZ * 2) continue;
      for (let i = 0; i < 6; i++) {
        const a = Math.PI / 3 * i;
        const x = cx + HEX_SZ * Math.cos(a), y = cy + HEX_SZ * Math.sin(a);
        i === 0 ? ctx.moveTo(x, y) : ctx.lineTo(x, y);
      }
      ctx.closePath();
    }
  }
  ctx.stroke();
}

function isPOIRenderable(mapQ, mapR, meAct) {
  const cell = boardCells()[mapR]?.[mapQ];
  // Machine Gun Kane's next chapter (kane-jeep.js) is a quest hex too, and so
  // is VACANCY's next step (vacancy.js).
  // So is a room of Gaunt's clinic below that holds the next step (lab.js),
  // and Bonney's fire (bonney.js).
  if (!cell?.poi && !(typeof kaneQuestAt === 'function' && kaneQuestAt(mapQ, mapR)) &&
      !(typeof vacQuestAt === 'function' && vacQuestAt(mapQ, mapR)) &&
      !(typeof labQuestAt === 'function' && labQuestAt(mapQ, mapR)) &&
      !(typeof bonneyQuestAt === 'function' && bonneyQuestAt(mapQ, mapR)) &&
      !(typeof ncQuestAt === 'function' && ncQuestAt(mapQ, mapR))) return false;   // the Null Camp's next stage (nullcamp.js)
  const dist = boardDist(meAct.q, meAct.r, mapQ, mapR);
  const effectiveVR = getEffectiveVR();
  return dist <= effectiveVR || surveyedCells.has(`${mapQ}_${mapR}`); // NOSONAR S4158
}

// ── Pass 1c: Faint per-hex integer label (top-inside-border) ─────
function renderHexLabels(cam) {
  const { ox, oy, centreQ, centreR, viewQ, viewR } = cam;
  const fontPx = Math.max(8, Math.round(HEX_SZ * 0.18));
  ctx.save();
  ctx.font         = `${fontPx}px sans-serif`;
  ctx.textAlign    = 'center';
  ctx.textBaseline = 'top';
  ctx.fillStyle    = 'rgba(160,160,160,0.5)';
  for (let dr = -viewR; dr <= viewR; dr++) {
    for (let dq = -viewQ; dq <= viewQ; dq++) {
      const vq   = centreQ + dq;
      const vr   = centreR + dr;
      // boardNorm() wraps on the surface and bounds-checks in the
      // tunnels, where off-board is solid rock and simply not drawn.
      const _n = boardNorm(vq, vr);
      if (!_n) continue;
      const mapQ = _n.q, mapR = _n.r;
      const px = hexToPixel(vq, vr, HEX_SZ);
      const cx = px.x + ox;
      const cy = px.y + oy;
      if (cx < -HEX_SZ * 2 || cx > cssWidth  + HEX_SZ * 2) continue;
      if (cy < -HEX_SZ * 2 || cy > cssHeight + HEX_SZ * 2) continue;
      const ty = cy - HEX_SZ * 0.78;
      // hexLabel is a permutation sized for the surface grid; underground
      // just number the cells in row order -- a 16x10 board is small enough
      // that a scrambled id would be noise rather than a landmark.
      ctx.fillText(myDepth ? (mapR * boardCols() + mapQ + 1)
                           : hexLabel[mapR * MAP_COLS + mapQ], cx, ty);
    }
  }
  ctx.restore();
}

// ── POI hex outline (yellow, pulsing, visible cells only) ──────────
function renderPOIOutlines(cam) {
  const { ox, oy, centreQ, centreR, viewQ, viewR, meAct } = cam;
  const _poiAlpha = 0.7 + 0.2 * Math.sin(performance.now() / 400);
  ctx.strokeStyle = `rgba(255,210,0,${_poiAlpha})`;
  ctx.lineWidth   = 3;
  ctx.globalAlpha = 1;
  for (let dr = -viewR; dr <= viewR; dr++) {
    for (let dq = -viewQ; dq <= viewQ; dq++) {
      const vq   = centreQ + dq;
      const vr   = centreR + dr;
      // boardNorm() wraps on the surface and bounds-checks in the
      // tunnels, where off-board is solid rock and simply not drawn.
      const _n = boardNorm(vq, vr);
      if (!_n) continue;
      const mapQ = _n.q, mapR = _n.r;
      const px   = hexToPixel(vq, vr, HEX_SZ);
      const cx   = px.x + ox;
      const cy   = px.y + oy;
      if (cx < -HEX_SZ * 2 || cx > cssWidth  + HEX_SZ * 2) continue;
      if (cy < -HEX_SZ * 2 || cy > cssHeight + HEX_SZ * 2) continue;
      if (!isPOIRenderable(mapQ, mapR, meAct)) continue;
      drawHexPath(ctx, cx, cy, HEX_SZ - 1);
      ctx.stroke();
    }
  }
}

// ── Current hex outline highlight ─────────────────────────────────
function renderCurrentHex(cam) {
  if (myId < 0 || !players[myId]?.on) return;
  const { ox, oy, meAct } = cam;
  const mePx = hexToPixel(meAct.q, meAct.r, HEX_SZ);
  // On the divider, not inset: an inset outline reads as a second line.
  drawHexPath(ctx, mePx.x + ox, mePx.y + oy, HEX_SZ);
  ctx.globalAlpha = 1;
  ctx.strokeStyle = 'rgba(90,90,90,0.5)';
  ctx.lineWidth   = 1;
  ctx.stroke();
}

function closestWrapCoords(rp, meRp) {
  if (!boardWraps()) return { vq: rp.q, vr: rp.r };   // tunnels are walled
  let vq = rp.q, vr = rp.r, bestD = Infinity;
  for (let dq2 = -1; dq2 <= 1; dq2++) {
    for (let dr2 = -1; dr2 <= 1; dr2++) {
      const d = hexDist(meRp.q, meRp.r, rp.q + dq2 * MAP_COLS, rp.r + dr2 * MAP_ROWS);
      if (d < bestD) { bestD = d; vq = rp.q + dq2 * MAP_COLS; vr = rp.r + dr2 * MAP_ROWS; }
    }
  }
  return { vq, vr };
}

// ── Pass 1e: Remains — where survivors fell ───────────────────────
// Drawn whatever the fog, like the caravan and the Doom (world-entities.js):
// every client is told about a fall, and the survivor who fell has to be able
// to find the way back to their pack. A grave marker knocked together from
// two broken boards lashed into a cross (drawBrokenCross), with a rag in the
// fallen archetype's colour tied to one arm, set in the hex's lower-left so it
// clears the centred character icon, the below-us marker (bottom edge) and the
// hex label (top). No name on it, and no ring round it: it is allowed to sit
// half lost in the ground it stands in, like a real one. It fades over its
// last few days, so a grave about to be reclaimed (GROUND_AGE_DAYS) reads as one.
function renderRemains(cam) {
  if (typeof remains === 'undefined' || !remains.length) return;
  const { ox, oy, meRp } = cam;
  const rad = Math.max(5, HEX_SZ * 0.15);
  for (const rm of remains) {
    const { vq, vr } = closestWrapCoords(rm, meRp);
    const px = hexToPixel(vq, vr, HEX_SZ);
    const cx = px.x + ox - HEX_SZ * 0.40;
    const cy = px.y + oy + HEX_SZ * 0.30;
    if (cx < -HEX_SZ * 2 || cx > cssWidth  + HEX_SZ * 2) continue;
    if (cy < -HEX_SZ * 2 || cy > cssHeight + HEX_SZ * 2) continue;
    const left = groundDaysLeft(rm.d);
    ctx.save();
    ctx.globalAlpha = left < 5 ? 0.4 + 0.12 * left : 1;
    // Seeded by where it stands and whose it is: the same grave looks the same
    // on every screen and every frame.
    const seed = ((rm.q | 0) * 73856093) ^ ((rm.r | 0) * 19349663) ^ ((rm.pid | 0) * 83492791);
    drawBrokenCross(ctx, cx, cy + rad * 0.7, Math.max(18, HEX_SZ * 0.46), seed,
                    ARCHETYPE_COLORS[rm.pid] ?? PLAYER_COLORS[rm.pid] ?? '#8A7F6A', weatherNow);
    ctx.restore();
  }
}

// A survivor's colour as a rag that has been out in the wasteland: most of
// the dye gone, the rest muddied toward dust. #RRGGBB in, rgb() out.
function fadedRag(hex) {
  const m = /^#?([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})$/i.exec(hex || '');
  if (!m) return '#6E6150';
  const DUST = [92, 80, 64], k = 0.7;
  const c = [1, 2, 3].map((i, j) => Math.round(parseInt(m[i], 16) * (1 - k) + DUST[j] * k));
  return `rgb(${c[0]},${c[1]},${c[2]})`;
}

// A grave marker knocked together from two broken boards lashed into a cross,
// planted at (x, y) on the ground and about s tall. Inked like the tile art:
// a dark outline, flat weathered wood with a shadow side and a few strokes of
// grain, splintered ends where the boards snapped, rope wound across the
// joint, and a rag in `color` tied round one arm, stirring downwind (wind.js).
// seed picks the lean, which ends broke and how, the knots and the rag's arm.
function drawBrokenCross(g, x, y, s, seed, color, now) {
  const h = (k) => {
    let v = Math.imul(seed ^ Math.imul(k + 1, 0x9E3779B1), 0x85EBCA6B);
    v ^= v >>> 13; v = Math.imul(v, 0xC2B2AE35); v ^= v >>> 16;
    return (v >>> 0) / 4294967296;
  };
  const INK = '#140C06', lw = Math.max(1, s * 0.035);
  const TAU = Math.PI * 2;
  // One board along +x from a to b, centred on y = 0, w wide. A snapped end is
  // a row of sharp splinters, the longest ones a full board-width long; a
  // sawn end is square.
  const boardPath = (a, b, w, brkA, brkB, k) => {
    const jag = (end, dir) => {                    // dir: +1 at b, -1 at a
      const n = 3 + ((h(k + 1) * 2) | 0), out = [];
      for (let i = 0; i <= n; i++) {
        const tip = i % 2 === 0;
        const back = tip ? w * 0.15 * h(k + 2 + i) : w * (0.7 + 0.6 * h(k + 9 + i));
        out.push([end - dir * back, -w / 2 + w * i / n]);
      }
      return out;
    };
    const pts = [[a, -w / 2], [(a + b) / 2, -w / 2 + (h(k) - 0.5) * w * 0.1]];
    if (brkB) pts.push(...jag(b, 1)); else pts.push([b, -w / 2], [b, w / 2]);
    pts.push([(a + b) / 2, w / 2 + (h(k + 3) - 0.5) * w * 0.1]);
    if (brkA) pts.push(...jag(a, -1).reverse()); else pts.push([a, w / 2]);
    g.beginPath();
    pts.forEach(([px, py], i) => (i ? g.lineTo(px, py) : g.moveTo(px, py)));
    g.closePath();
  };
  const board = (a, b, w, brkA, brkB, wood, k) => {
    boardPath(a, b, w, brkA, brkB, k);
    g.fillStyle = wood; g.fill();
    g.save();
    g.clip();
    g.fillStyle = 'rgba(28,16,6,0.42)';            // the side away from the light
    g.fillRect(a - w, w * 0.1, b - a + 2 * w, w);
    g.fillStyle = 'rgba(255,236,200,0.16)';        // the lit edge
    g.fillRect(a - w, -w / 2, b - a + 2 * w, w * 0.18);
    g.strokeStyle = 'rgba(28,16,6,0.5)';           // grain, and a knot
    g.lineWidth = Math.max(0.5, lw * 0.55);
    for (const gy of [-0.18, 0.22]) {
      g.beginPath();
      for (let i = 0; i <= 8; i++) {
        const gx = a + (b - a) * i / 8;
        const yy = gy * w + Math.sin(i * 1.3 + h(k + 4) * 6) * w * 0.05;
        if (i) g.lineTo(gx, yy); else g.moveTo(gx, yy);
      }
      g.stroke();
    }
    g.beginPath();
    g.ellipse(a + (b - a) * (0.2 + 0.25 * h(k + 5)), (h(k + 6) - 0.5) * w * 0.3, w * 0.16, w * 0.09, 0, 0, TAU);
    g.stroke();
    g.restore();
    g.strokeStyle = INK; g.lineWidth = lw; g.lineJoin = 'round';
    g.stroke();
  };

  g.save();
  g.translate(x, y);
  // A low heap of turned dirt, lit on top, and the marker's shadow.
  g.fillStyle = 'rgba(0,0,0,0.3)';
  g.beginPath(); g.ellipse(s * 0.16, s * 0.04, s * 0.4, s * 0.09, 0, 0, TAU); g.fill();
  g.beginPath();
  g.moveTo(-s * 0.27, s * 0.05);
  g.bezierCurveTo(-s * 0.2, -s * 0.07, s * 0.2, -s * 0.07, s * 0.27, s * 0.05);
  g.closePath();
  g.fillStyle = '#4C3826'; g.fill();
  g.strokeStyle = INK; g.lineWidth = lw; g.stroke();
  g.strokeStyle = 'rgba(140,110,78,0.6)'; g.lineWidth = Math.max(0.6, lw * 0.6);
  g.beginPath(); g.moveTo(-s * 0.16, -s * 0.02); g.quadraticCurveTo(0, -s * 0.06, s * 0.14, -s * 0.025); g.stroke();

  // The boards, leaning: a planted grave marker never stands true. Weathered
  // grey-brown wood, no brighter than the ground it is planted in.
  g.rotate((h(20) - 0.5) * 0.3);
  const W = s * 0.14, barY = -s * (0.62 + 0.06 * h(21)), top = s * (0.92 + 0.08 * h(22));
  const brokeLeft = h(25) < 0.5;
  const L0 = -s * (0.38 + 0.06 * h(26)), L1 = s * (0.38 + 0.06 * h(27));
  const barTilt = (h(24) - 0.5) * 0.2;
  // The post, snapped off at the top.
  g.save(); g.rotate(-Math.PI / 2); board(-s * 0.03, top, W, false, true, '#857055', 30); g.restore();
  // The bar, lashed on a little askew, snapped at one end.
  g.save();
  g.translate(0, barY);
  g.rotate(barTilt);
  board(L0, L1, W * 0.9, brokeLeft, !brokeLeft, '#917B5E', 40);
  // Rope: a few tight turns across the joint, both ways, and a loose end.
  const r = W * 0.62, rope = Math.max(0.8, W * 0.17);
  const turns = [[-r, r * 0.9, r, -r * 0.9, -0.2], [-r, r * 0.9, r, -r * 0.9, 0.2], [-r, -r * 0.9, r, r * 0.9, 0]];
  g.lineCap = 'round';
  for (const [ax, ay, bx, by, off] of turns) {
    const ox = off * r;
    g.beginPath(); g.moveTo(ax + ox, ay); g.lineTo(bx + ox, by);
    g.strokeStyle = INK; g.lineWidth = rope + lw * 1.4; g.stroke();
    g.strokeStyle = '#A89067'; g.lineWidth = rope; g.stroke();
  }
  g.beginPath(); g.moveTo(r * 0.5, r * 0.7);
  g.quadraticCurveTo(r * 1.2, r * 1.6, r * 0.7, r * 2.7);
  g.strokeStyle = INK; g.lineWidth = rope * 0.7 + lw; g.stroke();
  g.strokeStyle = '#A89067'; g.lineWidth = rope * 0.7; g.stroke();

  // Their rag: a strip of the fallen survivor's colour knotted round the
  // sound arm, hanging and lifting on the wind (wind.js), its tail torn.
  const ex = brokeLeft ? L1 - W * 0.9 : L0 + W * 0.9;
  const rag = fadedRag(color);
  const wx = typeof Wind !== 'undefined' ? Wind.x * Wind.s : 0.2;
  const len = s * 0.3, rw = W * 0.5, ph = h(29) * TAU;
  const dirx = Math.max(-0.9, Math.min(0.9, wx * 1.2)), diry = 1;
  const dl = Math.hypot(dirx, diry), ux = dirx / dl, uy = diry / dl;
  const N = 6, L = [], R = [];
  for (let i = 0; i <= N; i++) {
    const t = i / N;
    const wav = Math.sin(t * 4 - now * 0.007 + ph) * W * 0.35 * t;
    const cx = ex + ux * len * t - uy * wav, cy = W * 0.45 + uy * len * t + ux * wav;
    const half = rw * (1 - 0.3 * t) / 2;
    L.push([cx - uy * half, cy + ux * half]);
    R.push([cx + uy * half, cy - ux * half]);
  }
  const tipX = ex + ux * len * 0.9, tipY = W * 0.45 + uy * len * 0.9;   // the torn notch
  g.beginPath();
  L.forEach(([px, py], i) => (i ? g.lineTo(px, py) : g.moveTo(px, py)));
  g.lineTo(tipX, tipY);
  for (let i = R.length - 1; i >= 0; i--) g.lineTo(R[i][0], R[i][1]);
  g.closePath();
  g.fillStyle = rag; g.fill();
  g.strokeStyle = INK; g.lineWidth = lw; g.lineJoin = 'round'; g.stroke();
  // The knot: a band round the arm.
  g.beginPath();
  g.rect(ex - rw * 0.55, -W * 0.5, rw * 1.1, W);
  g.fillStyle = rag; g.fill(); g.stroke();
  g.restore();
  g.restore();
}

// Survivors sharing a hex ride as a pack: two staggered lanes, the leader at
// the front (right), every pawn shrunk to fit -- the old ring of full-size
// markers buried most of the faces under each other's bikes. PACK_SCALE[n]
// is the pawn size for n on the hex; packSlot() gives the idx'th pawn's
// offset from the hex centre, in HEX_SZ.
const PACK_SCALE = [1, 1, 0.8, 0.72, 0.66, 0.6, 0.56];
function packSlot(idx, n) {
  if (n < 2) return { fx: 0, fy: 0, s: 1 };
  const span = Math.min(1.28, 0.32 * (n - 1));
  return { fx: -span / 2 + idx * span / (n - 1), fy: idx % 2 ? 0.24 : -0.24,
           s: PACK_SCALE[Math.min(n, PACK_SCALE.length - 1)] };
}

// ── Pass 2: Character icons ────────────────────────────────────────
// Per seat, the portrait circle's offset from the pawn's anchor, as drawn last
// frame: where a riding ghost goes BEFORE the pawn is drawn (ghosts.js).
const pawnPortraitOff = [];
function renderCharacters(cam) {
  const { ox, oy, meRp } = cam;
  easeBikes();

  // Group active players by their snapped hex key so co-located players
  // can ride as a pack instead of stacking on one point.
  const hexGroups = new Map(); // "q_r" -> [{ i, vq, vr }, ...]
  for (let i = 0; i < MAX_PLAYERS; i++) {
    if (!players[i].on) continue;
    // Only survivors on the board we are looking at get a marker. Someone
    // below us is drawn as a hatch marker instead, further down.
    if (!playerViewPos(i)) continue;
    const { vq, vr } = closestWrapCoords(renderPos[i], meRp);
    const key = `${Math.round(vq)}_${Math.round(vr)}`;
    if (!hexGroups.has(key)) hexGroups.set(key, []);
    hexGroups.get(key).push({ i, vq, vr });
  }

  const pawns = [];
  for (const group of hexGroups.values()) {
    group.forEach(({ i, vq, vr }, idx) => {
      const pp = hexToPixel(vq, vr, HEX_SZ);
      const { fx, fy, s } = packSlot(idx, group.length);
      pawns.push({ i, n: group.length, s, x: pp.x + ox + fx * HEX_SZ, y: pp.y + oy + fy * HEX_SZ });
    });
  }
  // Top of the screen first: a pawn on a bike spans most of its hex, so
  // the one nearer the viewer has to overlap the one behind, not the reverse.
  pawns.sort((a, b) => a.y - b.y);

  for (const { i, n, s, x, y } of pawns) {
    if (x < -HEX_SZ * 2 || x > cssWidth  + HEX_SZ * 2) continue;
    if (y < -HEX_SZ * 2 || y > cssHeight + HEX_SZ * 2) continue;
    const p = players[i];
    const _archColor = ARCHETYPE_COLORS[p.arch ?? 0] ?? PLAYER_COLORS[i];
    // A ghost riding them (ghosts.js) looms behind the portrait -- placed by
    // last frame's portrait offset, which only moves as a bike eases in --
    // and grips its rim after it, on this frame's exact circle.
    const pOff = pawnPortraitOff[i] || { dx: 0, dy: -HEX_SZ * s * ICON_SIZE_SCALE * 0.15, r: Math.max(10, HEX_SZ * s * 0.28) };
    if (typeof ghostBehindPawn === 'function') ghostBehindPawn(i, x + pOff.dx, y + pOff.dy, pOff.r);
    const tyre = drawCharIcon(ctx, x, y, HEX_SZ * s, {
      color: _archColor,
      label: i,
      isMe:  i === myId,
      // A pack drops the call signs and scores: at pack size they only
      // collide with the lane in front. The portraits say who is who.
      nm:    n > 1 ? undefined : p.nm,
      arch:  p.arch ?? 0,
      sc:    n > 1 ? undefined : (p.sc ?? 0),
      ride:  renderPos[i].bike ?? 0,
      face:  renderPos[i].face,
      kick:  renderPos[i].kick,
      mask:  !!p.eq?.includes(GHOST_WARD_ITEM),   // every seat's eq[] is in the broadcast
    });
    const pt = drawCharIcon.portrait;
    pawnPortraitOff[i] = { dx: pt.x - x, dy: pt.y - y, r: pt.r };
    if (typeof ghostOverPawn === 'function') ghostOverPawn(i, pt.x, pt.y, pt.r);
    // The flies and the stink round whoever has the Dshingus (dshingus.js).
    if (typeof dshOverPawn === 'function') dshOverPawn(i, pt.x, pt.y, pt.r);
    const rp  = renderPos[i];
    const exh = drawCharIcon.exhaust;
    if ((tyre || (exh && rp.kick !== null)) && bikeDust) {
      const cell = boardCell(Math.round(rp.q), Math.round(rp.r));
      const terr = cell ? cell.terrain : null;
      if (tyre) {
        const v = hexToPixel(rp.dq, rp.dr, 1);
        bikeDust.kick(i, (tyre.x - ox) / HEX_SZ, (tyre.y - oy) / HEX_SZ, v.x, v.y, terr, s);
      }
      // The kick-start's smoke, each puff on the frame its time comes round.
      // The one that catches spins the back tyre too, and that throws dirt.
      if (exh && rp.kick !== null) {
        for (const [t, what] of KICK_SMOKE) {
          if (t <= rp.kick0 || t > rp.kick) continue;
          bikeDust.exhaust((exh.x - ox) / HEX_SZ, (exh.y - oy) / HEX_SZ, -rp.face, what, s);
          if (t === KICK_CATCH && tyre) bikeDust.spin((tyre.x - ox) / HEX_SZ, (tyre.y - oy) / HEX_SZ, -rp.face, terr, s);
        }
      }
    }
  }

  // Survivors who have gone below. Their q/r is still pinned to the hatch they
  // used, so the marker lands on the right hex -- but that is usually the hex
  // someone else is standing on, so it is drawn LAST (over the character icons)
  // and pushed to the lower edge of the hex, clear of the centred icon and of
  // the name tag above it.
  for (let i = 0; i < MAX_PLAYERS; i++) {
    const p = players[i];
    if (!p.on || !playerIsBelowUs(i)) continue;
    const dpx = hexToPixel(p.q, p.r, HEX_SZ);
    const dcx = dpx.x + ox;
    const dcy = dpx.y + oy + HEX_SZ * 0.46;
    if (dcx < -HEX_SZ * 2 || dcx > cssWidth  + HEX_SZ * 2) continue;
    if (dcy < -HEX_SZ * 2 || dcy > cssHeight + HEX_SZ * 2) continue;
    const rad = Math.max(4, HEX_SZ * 0.17);
    ctx.save();
    ctx.fillStyle   = '#0B0906';
    ctx.beginPath(); ctx.arc(dcx, dcy, rad * 1.22, 0, Math.PI * 2); ctx.fill();
    ctx.fillStyle   = ARCHETYPE_COLORS[p.arch ?? 0] ?? PLAYER_COLORS[i];
    ctx.beginPath(); ctx.arc(dcx, dcy, rad, 0, Math.PI * 2); ctx.fill();
    // Downward chevron: "gone under here".
    ctx.strokeStyle = '#0B0906';
    ctx.lineWidth   = Math.max(1.5, rad * 0.34);
    ctx.lineCap     = 'round';
    ctx.beginPath();
    ctx.moveTo(dcx - rad * 0.52, dcy - rad * 0.24);
    ctx.lineTo(dcx,              dcy + rad * 0.44);
    ctx.lineTo(dcx + rad * 0.52, dcy - rad * 0.24);
    ctx.stroke();
    ctx.restore();
  }
}

// ── Pass 2.5: Weather overlay + particles ─────────────────────────
// Hex darkening for every phase already happened per-hex during the terrain
// pass (drawCellOverlays) — this just spawns rain/fog/radioactive pulses over
// the storm hexes it found, and occasionally fires lightning: a sky-strike
// for rain storms, a hex-to-hex arc for chem storms, or a little faint
// static-energy flicker for creeping fog. Mist (phase 5) gets none of this —
// just the flat opaque hex fill from drawCellOverlays(), no particles at all.
function renderWeatherOverlay() {
  if (weatherPhase <= 0) return;

  const cfg     = STORM_PHASE_CFG[weatherPhase];
  const anchors = stormyHexesThisFrame;
  if (weatherParticles) {
    if (weatherPhase === 4) {
      // Fog has its own particle look entirely (heavy drifting puffs + rare
      // faint sparks) rather than the rain-line/radioactive-circle emit()
      // used by rain/storm/chem.
      weatherParticles.emitCreepingFog(0.16, anchors);
      if (cfg.staticBursts) weatherParticles.emitStatic(0.03, anchors);
    } else if (weatherPhase !== 5) {
      // Chem (3) emits the fewest, not the most. Its blips are sustained
      // Geiger pulses that sit in place for ~35-65 frames, where rain and
      // storm lines fall out of frame fast — so the same spawn rate piles up
      // several times the on-screen count. It used to emit 5 and read as a
      // wall of green dots.
      const count = weatherPhase === 1 ? 2 : weatherPhase === 2 ? 4 : 2;
      weatherParticles.emit(count, weatherPhase, cssWidth, cssHeight, anchors);
      if (weatherPhase === 1 || weatherPhase === 2) {
        weatherParticles.emitFog(weatherPhase === 1 ? 0.06 : 0.1, anchors);
      }
    }
  }
  if (cfg.lightning && lightningSystem) {
    lightningSystem.maybeStrike(anchors, weatherNow, LIGHTNING_MIN_GAP_MS, LIGHTNING_STRIKE_CHANCE);
  }
  if (cfg.arcLightning && lightningSystem) {
    lightningSystem.maybeArc(anchors, weatherNow, ARC_MIN_GAP_MS, ARC_STRIKE_CHANCE);
  }

  if (lightningSystem) {
    lightningSystem.update(weatherNow);
    lightningSystem.render(ctx, weatherNow, HEX_SZ, cssWidth, cssHeight);
  }
}

// ── Pass 2.5: Quake overlay — fault-line dust ─────────────────────
// Per-hex shake jitter and the whole-view camera shake already happened
// earlier (renderHexTerrain / buildCamera); this just kicks up dust along
// the fault line. Individual dust motes outlive the quake itself (long ttl
// in _spawnDust) so the cloud keeps drifting and dissipating for a couple
// seconds after the shaking has already stopped.
// NOTE: weatherParticles.update()/render() are NOT called from here or from
// renderWeatherOverlay() — a quake can happen in clear weather, so ticking
// the shared particle pool must not depend on weatherPhase being active.
// See the 'weather_particles' layer below.
function renderQuakeOverlay() {
  if (!quakeField || !quakeField.quakes.length || !weatherParticles) return;
  for (const quake of quakeField.quakes) {
    if (quake.env <= 0.02) continue;
    const pts = quakePixelsThisFrame.get(quake.id);
    if (!pts) continue;
    const anchors = pts.filter(Boolean).map(p => ({ x: p.x, y: p.y, spread: HEX_SZ }));
    for (let i = 0; i < 2; i++) weatherParticles.emitDust(QUAKE_DUST_CHANCE * quake.env, anchors);
  }
  // Extra, heavier dust specifically over hexes the quake leveled from
  // Settlement to Open Scrub — on top of the regular fault-line dust above.
  if (quakeConvertedPixelsThisFrame.length) {
    const convertedAnchors = quakeConvertedPixelsThisFrame.map(p => ({ x: p.x, y: p.y, spread: HEX_SZ }));
    for (let i = 0; i < 6; i++) weatherParticles.emitDust(QUAKE_CONVERTED_DUST_CHANCE, convertedAnchors);
  }
}

// ── Underground: the tremor from above ───────────────────────────
// What reaches the tunnels is the shaking -- buildCamera()'s whole-view shake
// is deliberately not depth-gated -- and a fine sift of grit shaken loose from
// the ceiling over every open cell in sight. Collapsed Tunnel (15) is solid
// rock with nowhere for it to fall, so renderHexTerrain leaves it out. Much
// lighter than the fault-line dust: nothing ruptured down here, it just shook.
function renderTunnelTremor() {
  if (!weatherParticles || !tunnelTremorPixelsThisFrame.length) return;
  const env = quakeField.peakEnvelope();
  if (env <= 0.02) return;
  const anchors = tunnelTremorPixelsThisFrame.map(p => ({ x: p.x, y: p.y, spread: HEX_SZ }));
  for (let i = 0; i < QUAKE_TUNNEL_SIFT_ROLLS; i++) {
    weatherParticles.emitSift(QUAKE_TUNNEL_SIFT_CHANCE * env, anchors);
  }
}

// ── Underground tint ──────────────────────────────────────────────
// A cold, heavy vignette so the bunker tunnels never read as "the surface map
// at night". Drawn over the board but under the time-of-day tint, because the
// day/night cycle still runs while you are down there -- your AP budget does
// not stop just because you cannot see the sky.
function renderUnderground() {
  if (!myDepth) return;
  drawDarkUnderLights((c) => {
    c.globalAlpha = 0.34;
    c.fillStyle   = 'rgb(6,8,14)';
    c.fillRect(0, 0, cssWidth, cssHeight);
    // Radial falloff centred on the viewport -- the lamp only reaches so far.
    const g = c.createRadialGradient(
      cssWidth / 2, cssHeight / 2, HEX_SZ * 0.5,
      cssWidth / 2, cssHeight / 2, Math.max(cssWidth, cssHeight) * 0.62);
    g.addColorStop(0,   'rgba(0,0,0,0)');
    g.addColorStop(0.55,'rgba(0,0,0,0.45)');
    g.addColorStop(1,   'rgba(0,0,0,0.92)');
    c.globalAlpha = 1;
    c.fillStyle   = g;
    c.fillRect(0, 0, cssWidth, cssHeight);
  });
}

// ── Darkness the section lights cut through ───────────────────────
// fill(c) paints a darkness layer -- the underground vignette, the night tint
// -- onto c. With no lit tunnel cell on screen that is just ctx. With some,
// it goes onto an offscreen canvas first, a soft hole is cut out of it under
// every lit cell (deeper the brighter the tube), and the result goes over the
// board: the corridors the lights reach stay as bright as the art, at any
// distance and at any hour, and the dark closes in again between them.
let _darkCanvas = null, _darkCtx = null;
function drawDarkUnderLights(fill) {
  // A burning flare (flare-field.js) cuts its own hole, on either board.
  const flareLit = flareField ? flareField.lit : [];
  if (!tunnelLitThisFrame.length && !flareLit.length) {
    ctx.save();
    fill(ctx);
    ctx.restore();
    return;
  }
  if (!_darkCanvas) {
    _darkCanvas = document.createElement('canvas');
    _darkCtx    = _darkCanvas.getContext('2d');
  }
  if (_darkCanvas.width !== canvas.width || _darkCanvas.height !== canvas.height) {
    _darkCanvas.width  = canvas.width;
    _darkCanvas.height = canvas.height;
  }
  const c = _darkCtx;
  c.setTransform(1, 0, 0, 1, 0, 0);
  c.clearRect(0, 0, _darkCanvas.width, _darkCanvas.height);
  c.setTransform(ctx.getTransform());
  c.save();
  fill(c);
  c.restore();
  c.save();
  c.globalCompositeOperation = 'destination-out';
  const rad = HEX_SZ * 1.35;
  for (const L of tunnelLitThisFrame) {
    const a = 0.95 * L.level;
    const g = c.createRadialGradient(L.x, L.y, 0, L.x, L.y, rad);
    g.addColorStop(0,    `rgba(0,0,0,${a})`);
    g.addColorStop(0.55, `rgba(0,0,0,${a * 0.8})`);
    g.addColorStop(1,    'rgba(0,0,0,0)');
    c.fillStyle = g;
    c.beginPath();
    c.arc(L.x, L.y, rad, 0, Math.PI * 2);
    c.fill();
  }
  // The flare's patch is wide and flat-topped, squashed into the 3/4 view.
  for (const L of flareLit) {
    const a = 0.88 * L.level;
    c.save();
    c.translate(L.x, L.y);
    c.scale(1, 0.75);
    const g = c.createRadialGradient(0, 0, 0, 0, 0, L.rad);
    g.addColorStop(0,    `rgba(0,0,0,${a})`);
    g.addColorStop(0.5,  `rgba(0,0,0,${a * 0.85})`);
    g.addColorStop(1,    'rgba(0,0,0,0)');
    c.fillStyle = g;
    c.beginPath();
    c.arc(0, 0, L.rad, 0, Math.PI * 2);
    c.fill();
    c.restore();
  }
  c.restore();
  ctx.save();
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.globalAlpha = 1;
  ctx.drawImage(_darkCanvas, 0, 0);
  ctx.restore();
}

// ── The light on the floor ────────────────────────────────────────
// A cold fluorescent wash under each lit cell, stretched along the corridor
// (side to side in rooms and shafts). No fitting is drawn -- the light is
// the only sign of it. Under the survivors, which still reads as lit: the
// darkness passes that come after cut their holes right here.
const TUN_POOL_RGB = '150,212,172';
function _tubeAngle(L) {
  const op = L.op & 0x3F;
  if ((L.op & 0x80) || L.terrain === 12 || L.terrain === 13 || !op) return 0;
  let d = -1;
  for (let k = 0; k < 3 && d < 0; k++)
    if ((op >> k) & 1 && (op >> (k + 3)) & 1) d = k;   // a straight run through the cell
  if (d < 0) for (let k = 0; k < 6 && d < 0; k++) if ((op >> k) & 1) d = k;
  return (30 - 60 * d) * Math.PI / 180;               // side d sits at 30 - 60d degrees
}
function renderTunnelLights() {
  if (!myDepth || !tunnelLitThisFrame.length) return;
  const poolR = HEX_SZ;
  for (const L of tunnelLitThisFrame) {
    const lv = L.level;
    ctx.save();
    ctx.translate(L.x, L.y);
    ctx.rotate(_tubeAngle(L));
    ctx.globalCompositeOperation = 'lighter';
    ctx.scale(1.35, 0.85);
    const g = ctx.createRadialGradient(0, 0, 0, 0, 0, poolR);
    g.addColorStop(0,   `rgba(${TUN_POOL_RGB},${0.16 * lv})`);
    g.addColorStop(0.6, `rgba(${TUN_POOL_RGB},${0.06 * lv})`);
    g.addColorStop(1,   `rgba(${TUN_POOL_RGB},0)`);
    ctx.fillStyle = g;
    ctx.beginPath();
    ctx.arc(0, 0, poolR, 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();
  }
}

// ── Time-of-day tint overlay ──────────────────────────────────────
function renderTimeOfDay() {
  // Lerp displayAP: fast toward uiAP.val normally; slow drift to 0 while resting.
  // Exception: if nightFade > 0 a dawn event just fired — don't lerp toward 0 (BUG-13).
  // nightFade > 0 means dawn already happened; trust displayAP (snapped at dawn) not resting flag.
  const stillResting = uiResting.val && nightFade <= 0;
  const apTarget = stillResting ? 0 : uiAP.val;
  const lerpRate = stillResting ? RESTING_LERP_RATE : MOVING_LERP_RATE;
  displayAP += (apTarget - displayAP) * lerpRate;
  const phase = getTimePhase(displayAP);
  // Underground the section lights cut through the night as well: electric
  // light does not care where the sun is.
  const tint = (c) => {
    c.globalAlpha = phase.a;
    c.fillStyle   = `rgb(${phase.r},${phase.g},${phase.b})`;
    c.fillRect(0, 0, cssWidth, cssHeight);
  };
  // On the surface a burning flare cuts the night the same way.
  if ((myDepth || flareField?.lit.length) && phase.a > 0.02) { drawDarkUnderLights(tint); return; }
  ctx.save();
  tint(ctx);
  ctx.restore();
}

// ── Night linger fade (dawn transition) ──────────────────────────
function renderNightFade() {
  if (nightFade <= 0) return;
  ctx.save();
  ctx.globalAlpha = nightFade;
  ctx.fillStyle = 'rgb(15,8,40)';
  ctx.fillRect(0, 0, cssWidth, cssHeight);
  ctx.restore();
  nightFade = Math.max(0, nightFade - NIGHT_FADE_DECAY_RATE); // ~3 s at 60fps
}

// ── Render layers (drawn in order, bottom-to-top) ────────────────
// To disable a layer temporarily: add  enabled: false.
// To add a new layer: push a { name, draw } entry at the right position.
const LAYERS = [
  { name: 'terrain',      draw: (cam) => renderHexTerrain(cam) },
  // Water sway, cat's paws and glitter, heat shimmer, the gusts over grass,
  // glass glints (ground-fx.js) -- on the ground the terrain pass just drew,
  // under the grid and everything standing on it.
  { name: 'ground_fx',    draw: (cam) => { if (groundFx && !myDepth) groundFx.drawGround(ctx, cam, weatherNow, HEX_SZ, cssWidth, cssHeight, sunState(), weatherPhase); } },
  { name: 'grid',         draw: (cam) => renderGridLines(cam) },
  { name: 'hex_labels',   draw: (cam) => renderHexLabels(cam) },
  { name: 'poi_outlines', draw: (cam) => renderPOIOutlines(cam) },
  { name: 'current_hex',  draw: (cam) => renderCurrentHex(cam) },
  // Surface coordinates, like the piles they mark -- a fall below lands on
  // the hatch above, so underground there is nothing of theirs on this board.
  { name: 'remains',      draw: (cam) => { if (!myDepth) renderRemains(cam); } },
  // Debris landings on the ground -- scorch, the shockwave's dust ring --
  // under the pawns. The rest of the fall draws in debris_air/debris_light.
  { name: 'debris_ground', draw: (cam) => { if (debrisField && !myDepth) debrisField.drawGround(ctx, cam, HEX_SZ, cssWidth, cssHeight); } },
  // The world system and the weather live on the surface map. Underground
  // their coordinates would land on the wrong board entirely, so skip them
  // rather than drawing a caravan in a bunker corridor. The quake is the one
  // exception: it is felt below, as grit sifting down (renderTunnelTremor).
  // The caravan's convoy sticker spans most of its hex, so it goes UNDER the
  // survivors: a pawn trading at the caravan stays on top of it.
  { name: 'caravan',      draw: (cam) => { if (!myDepth) renderCaravan(cam); } },
  // Machine Gun Kane (kane-jeep.js): his camp, the house in the glass, the
  // jeep and its range ring while he waits for an answer -- under the pawns
  // like the caravan. His fire is kane_light, over the night tint.
  { name: 'kane',         draw: (cam) => { if (!myDepth) renderKane(cam); } },
  // VACANCY (vacancy.js): the sign's pole and dead tubes, the front desk, the
  // corridor's doorway -- under the pawns. What is lit is vacancy_light.
  { name: 'vacancy',      draw: (cam) => { if (!myDepth) renderVacancy(cam); } },
  // ONE-HAND BONNEY (bonney.js): her at her fire, Turnbull on the spit; the ash ring she leaves.
  { name: 'bonney',       draw: (cam) => { if (!myDepth && typeof renderBonney === 'function') renderBonney(cam); } },
  // The dust the Motorbikes kick up (bike-dust.js), under the pawns so each
  // bike sits in front of its own cloud. Fed by renderCharacters() below, so
  // it draws what the bikes threw up to last frame.
  { name: 'bike_dust',    draw: (cam) => { if (bikeDust) { bikeDust.update(); bikeDust.render(ctx, cam.ox, cam.oy, HEX_SZ, myDepth, cssWidth, cssHeight); } } },
  // The tunnel's section lights, under the survivors (renderTunnelLights).
  { name: 'tunnel_lights', draw: (_)  => renderTunnelLights() },
  // RUNAWAY SCIENCE (lab.js): Gaunt's three rooms, below only -- the needles,
  // the jars, his table. What glows is lab_light.
  { name: 'lab',          draw: (cam) => { if (myDepth && typeof renderLab === 'function') renderLab(cam); } },
  // Drifting ghosts (ghosts.js), under the pawns so a survivor walking through
  // one stays in front of it. A riding one is drawn round its pawn, inside
  // renderCharacters, on whichever board that pawn is on.
  { name: 'ghosts',       draw: (cam) => { if (!myDepth) renderGhosts(cam); } },
  { name: 'characters',   draw: (cam) => renderCharacters(cam) },
  // His bursts: tracers, the muzzle flash, the brass -- over the pawns they hit.
  { name: 'kane_fx',      draw: (cam) => { if (!myDepth) renderKaneFx(cam); } },
  { name: 'doom',         draw: (cam) => { if (!myDepth) renderDoom(cam); } },
  // Dust devils wander over the pawns, and cloud shadows fall on everything
  // standing on the ground; both under the weather and the night tint.
  { name: 'dust_devils',  draw: (cam) => { if (groundFx && !myDepth) groundFx.drawDevils(ctx, cam, weatherNow, HEX_SZ, cssWidth, cssHeight, sunState(), weatherPhase); } },
  { name: 'cloud_shadows', draw: (cam) => { if (groundFx && !myDepth) groundFx.drawClouds(ctx, cam, HEX_SZ, cssWidth, cssHeight, sunState(), weatherPhase); } },
  // The Understory's spore flights and burst motes: in the air over the
  // ground and the entities, under the weather (eco-field.js drawAir).
  { name: 'eco_air',      draw: (cam) => { if (ecoField && !myDepth) ecoField.drawAir(ctx, cam, weatherNow, HEX_SZ, cssWidth, cssHeight); } },
  { name: 'weather',      draw: (_)   => { if (!myDepth) renderWeatherOverlay(); } },
  { name: 'quake',        draw: (_)   => { if (myDepth) renderTunnelTremor(); else renderQuakeOverlay(); } },
  // Ticks unconditionally — shared by weather (gated above) and quake dust
  // (not weather-gated), so it must run regardless of weatherPhase.
  // Fire particles emit here too (not weather-gated — a fire burns
  // regardless of weatherPhase) so they share one update/render pass.
  // renderFireGlow() runs first so the firelight pool lands *under* the licks;
  // it deliberately spills over characters standing on the hex, which lights
  // them by the fire rather than leaving them flatly lit inside it.
  { name: 'weather_particles', draw: (_) => { if (weatherParticles) { weatherParticles.renderFireGlow(ctx, fireHexesThisFrame); weatherParticles.emitFire(fireHexesThisFrame); weatherParticles.update(); weatherParticles.render(ctx); } } },
  { name: 'ash',          draw: (cam) => { if (ashParticles && !myDepth) { ashParticles.update(gameMap, HEX_SZ); ashParticles.render(ctx, cam.ox, cam.oy, HEX_SZ); } } },
  // Debris smoke trails and plumes: high over everything, but still under the
  // time-of-day tint -- smoke is not a light source and goes dark at night.
  { name: 'debris_air',   draw: (cam) => { if (debrisField && !myDepth) debrisField.drawAir(ctx, cam, HEX_SZ, cssWidth, cssHeight); } },
  // A flare's smoke and chute, under the tint like the debris smoke. It also
  // records where the flare's light falls, so it must run before the
  // 'underground' and 'time_of_day' darkness passes that cut holes for it.
  // Not depth-gated: below ground the flare burns in the hand.
  { name: 'flare_air',    draw: (cam) => { if (flareField) flareField.drawAir(ctx, cam, HEX_SZ, cssWidth, cssHeight); } },
  { name: 'underground',  draw: (_)   => renderUnderground() },
  { name: 'time_of_day',  draw: (_)   => renderTimeOfDay() },
  { name: 'night_fade',   draw: (_)   => renderNightFade() },
  // The fireballs, sparks, flashes and glowing craters go OVER the tint: they
  // are light, and a fireball at night should be the brightest thing there.
  { name: 'debris_light', draw: (cam) => { if (debrisField && !myDepth) debrisField.drawLight(ctx, cam, HEX_SZ, cssWidth, cssHeight); } },
  // The flare's red light, its star, drips and flashes: over the tint.
  { name: 'flare_light',  draw: (cam) => { if (flareField) flareField.drawLight(ctx, cam, HEX_SZ, cssWidth, cssHeight, myDepth ? 1 : 1 - sunState().day); } },
  // Kane's fire (kane-jeep.js): he only lights it after dusk, so it is light
  // over the tint, the same reasoning as the fireballs above.
  { name: 'kane_light',   draw: (cam) => { if (!myDepth) renderKaneLight(cam); } },
  // VACANCY's neon, the desk lamp, the corridor's strip light and the windows
  // of the houses that checked in (vacancy.js): light, so over the tint too.
  { name: 'vacancy_light', draw: (cam) => { if (!myDepth) renderVacancyLight(cam); } },
  // The fungus, the brine and the sixty-year lamp in Gaunt's rooms (lab.js).
  { name: 'lab_light',    draw: (cam) => { if (myDepth && typeof renderLabLight === 'function') renderLabLight(cam); } },
  // Bonney's fire is a light, and its smoke stands up past your vision (bonney.js).
  { name: 'bonney_light', draw: (cam) => { if (!myDepth && typeof renderBonneyLight === 'function') renderBonneyLight(cam); } },
];

// ── Render ──────────────────────────────────────────────────────
function render() {
  ctx.clearRect(0, 0, cssWidth, cssHeight);
  ctx.fillStyle = '#050301';
  ctx.fillRect(0, 0, cssWidth, cssHeight);

  weatherNow = Date.now();
  stormyHexesThisFrame = [];
  quakePixelsThisFrame = new Map();
  quakeConvertedPixelsThisFrame = [];
  tunnelTremorPixelsThisFrame = [];
  tunnelLitThisFrame = [];
  fireHexesThisFrame = [];
  // The wind first: debris, every particle system and ground-fx.js read it
  // this frame. The gust it feels is the one over us (last frame's position).
  if (typeof Wind !== 'undefined') {
    const me = myId >= 0 ? renderPos[myId] : { q: 0, r: 0 };
    Wind.update(weatherNow, weatherPhase, myDepth, me.q, me.r);
  }
  if (groundFx) groundFx.beginFrame();
  if (quakeField) quakeField.update(weatherNow);
  if (debrisField) debrisField.update(weatherNow);
  if (flareField) flareField.update(weatherNow);

  lerpPlayerPositions();
  const cam = buildCamera();

  for (const layer of LAYERS) {
    if (layer.enabled !== false) layer.draw(cam);
  }

  requestAnimationFrame(render);
}
