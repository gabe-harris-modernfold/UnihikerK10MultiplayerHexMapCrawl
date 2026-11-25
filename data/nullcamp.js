// ── nullcamp.js ─────────────────────────────────────────────────────────────
// THE NULL CAMP (nullcamp.hpp, docs/null-meridian-group.md): one Meridian
// site on one Open Scrub hex, three stages read in order. Step on the hex and
// the stage it is waiting on opens (ncOnArrival in nullcamp.hpp); a stage a
// hazard threw you out of is still there -- step off and back on.
//
// State is worldState.nc (the server's "nc" object, merged in by
// _applyWorldState in network.js): { q, r, st } -- st = stages read, 3 = done.
//
// What is here:
//   * the camp's landmark tile (tiles.json poi "0_13"), through questTileKey()
//     in engine.js, and the quests' yellow outline while a stage is waiting
//     (ncQuestAt, renderer.js isPOIRenderable);
//   * the log lines that tell a survivor the camp exists, which way it lies
//     and what the next stage wants: ev nc "hum" (within a few hexes, once a
//     day), ev nc "stage" (somebody read one), a scene opening, and one line
//     on joining a world whose camp is already under way.
// Nothing is drawn in code: with no atlas the camp is plain scrub under the
// outline.

const NC_STAGES = 3;
const NC_TILE = '0_13';   // Open Scrub cell 13: tents round a glass floor
// What each stage wants -- the "hint" in each file's "meridian" block
// (scripts/gen_null_meridian.py). Index = stages already read.
const NC_HINTS = [
  'Reach the camp, and find out whose grave is in the sewn tent.',
  'Read the roster in the gallery. Count the names.',
  'Choose which instrument to sound at the node.',
];
const NC_STAGE_NAMES = ['', 'the sewn tent', 'the roster', 'the node'];

function ncState() { return worldState.nc || null; }
function ncMe() { return myId >= 0 ? players[myId] : null; }

// The landmark tile for (q, r), or null. The camp keeps its tile once the
// node holds its note: the place is still there.
function ncTileKey(q, r) {
  const n = ncState();
  return n && n.q === q && n.r === r ? NC_TILE : null;
}

// Is (q, r) where the next stage waits? Same sight rule as a POI.
function ncQuestAt(q, r) {
  const n = ncState();
  return !!n && !myDepth && n.q >= 0 && n.st < NC_STAGES && n.q === q && n.r === r;
}

// "4 hexes to the north-east", or '' when we cannot say.
function ncWhere(q, r) {
  const b = typeof vacBearing === 'function' ? vacBearing(q, r) : null;
  if (!b) return '';
  return b.d ? `${b.d} hex${b.d === 1 ? '' : 'es'} to the ${b.dir}` : 'under your feet';
}

// Called from _applyWorldState: one line on joining, saying the camp is
// there, which way it lies and what it wants next.
let _ncSeen = '';
function ncApplyWorld() {
  const n = ncState();
  if (!n || n.q < 0 || !ncMe()) return;
  const key = `${n.q}_${n.r}`;
  if (key === _ncSeen) return;
  _ncSeen = key;
  if (n.st >= NC_STAGES) return;
  const where = ncWhere(n.q, n.r);
  // Nobody has been there yet: the one line that says it exists and which way
  // it lies -- one hex on a 75 x 57 map is not found by walking about, and the
  // hum only reaches a few hexes.
  if (n.st <= 0) {
    addLog(`<span class="log-mv">♆ Somewhere${where ? ` ${where}` : ' out there'}, a note just under hearing: a ring of tents round a floor of glass. ${escHtml(NC_HINTS[0])}</span>`);
    return;
  }
  addLog(`<span class="log-mv">♆ The Null Camp${where ? `, ${where},` : ''} is waiting. ${escHtml(NC_HINTS[n.st])}</span>`);
}

// A stage opened under somebody (ev enc_start "nc", network.js).
function ncOnEncStart(ev) {
  const who = ev.pid === myId ? 'You' : (players[ev.pid]?.nm || `P${ev.pid}`);
  const WHERE = ['', 'walked into a ring of tents round a glass floor', 'went to the lectern at the edge of the glass',
                 'went down under the glass, to the node'];
  addLog(`<span class="log-col">♆ ${escHtml(who)} ${WHERE[ev.nc] || 'walked into the Null Camp'}</span>`);
  if (ev.pid === myId && NC_HINTS[(ev.nc | 0) - 1]) addLog(`<span class="log-mv">♆ ${escHtml(NC_HINTS[ev.nc - 1])}</span>`);
}

// ── Events (network.js dispatch) ───────────────────────────────────────────
// ev nc: w = hum | stage. The hum is unicast (d = hexes to the camp); a stage
// read is the world's (st = stages now read).
function _evNc(ev) {
  const mine = ev.pid === myId;
  const who = mine ? 'You' : (players[ev.pid]?.nm || `P${ev.pid}`);
  switch (ev.w) {
    case 'hum': {
      const where = ncWhere(ev.q, ev.r) || `${ev.d | 0} hexes off`;
      const line = `A note just under hearing, ${where}. Tents, and something flat that shines.`;
      addLog(`<span class="log-mv">♆ ${line}</span>`);
      showToast(`♆ ${line}`);
      break;
    }
    case 'stage': {
      const st = ev.st | 0;
      if (worldState.nc) worldState.nc.st = st;   // the next tick says so too; the outline should not wait for it
      if (st >= NC_STAGES) {
        addLog(`<span class="log-col">♆ ${escHtml(who)} sounded the node at the Null Camp. It took the note and it is holding it.</span>`);
        showBanner('THE NODE HOLDS', 'twelve of twelve');
      } else {
        addLog(`<span class="log-col">♆ ${escHtml(who)} finished with ${NC_STAGE_NAMES[st] || 'a stage'} at the Null Camp. Stage ${st} of ${NC_STAGES}.</span>`);
        addLog(`<span class="log-mv">♆ Next, on the same hex: ${escHtml(NC_HINTS[st])} Step off it and back on.</span>`);
        if (!mine) showToast(`♆ The Null Camp: stage ${st} of ${NC_STAGES} is read.`);
      }
      break;
    }
  }
  if (mine) updateSidebar();
}
