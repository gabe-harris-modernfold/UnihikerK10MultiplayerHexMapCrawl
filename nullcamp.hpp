// ── THE NULL CAMP (docs/null-meridian-group.md) ─────────────────────────────
// The minimal Meridian load path: one site, the Null Camp, on one Open Scrub
// hex, and its three stages from the "null_camp" pool in index.json (file =
// stage; the files live in data/encounters/meridian/null_camp/).
//
//   1 The Null Camp  reach the camp, find the grave in the sewn tent
//   2 The Roster     read the roster in the gallery
//   3 The Null Node  sound an instrument at the node
//
// This is NOT the Meridian Engine of docs/meridian-engine-spec.md. There is
// no figure, no per-survivor reveal, no pulse, no belief and no gateway: the
// camp is there for everyone from the first day, and finishing it ends
// nothing. It is the smallest thing that makes the three files playable.
//
// Scenes open server-side on arrival, like VACANCY's (vacancy.hpp): one
// reader at a time, and no POI is taken, so a stage a hazard threw you out of
// is still there -- step off the hex and back on. A stage counts when its
// scene is read to its last node (ncPartRead); the next arrival opens the
// next one. The stage is the world's, shared by the party.
//
// The hum: the first time each day a survivor comes within NC_HUM_RANGE hexes
// of an unfinished camp, they hear it (unicast, with the distance), so the
// camp can be found without stumbling onto its hex.
//
// wInit() (boot, regen, and before a save is restored) places a new camp.
// Persistence is its own file, /save/nullcamp.bin, like lab.bin -- no
// SAVE_VERSION bump; a save without it gets a camp placed on the loaded map.
//
// Caller holds G.mutex for everything here.

static constexpr uint8_t NC_STAGES      = 3;
static constexpr uint8_t NC_HUM_RANGE   = 6;    // hexes: the camp hums at anyone this close, once a day
// Placeholders, in line with VACANCY's 40 for a whole town. The spec's 300 a
// stage and 1,000 a quest belong to its 10,000-point economy, which is not built.
static constexpr int16_t NC_STAGE_SCORE = 20;   // to whoever reads a stage to its end
static constexpr int16_t NC_DONE_SCORE  = 40;   // ...and on top for the third
// EVT_NC's amt: what happened (wire "w", network-events.hpp NC_WHAT).
static constexpr uint8_t NC_EV_STAGE = 1, NC_EV_HUM = 2;

static constexpr uint8_t NCT_SCRUB = 0;         // Open Scrub (TERRAIN order in data/game-data.js)

struct NullCamp {
  int16_t q, r;            // the camp's hex on G.map; -1 = no camp
  uint8_t stage;           // stages read to the end, 0..NC_STAGES (NC_STAGES = the node holds its note)
  // Runtime only -- never saved
  uint8_t hummed[MAX_PLAYERS];   // it has hummed at them since the last dawn
  bool    saveWanted;
};
static NullCamp NC;

static inline bool ncLive() { return NC.q >= 0 && NC.stage < NC_STAGES; }

// ── Placement ───────────────────────────────────────────────────────────────
// Any Open Scrub hex with nothing else on it: no POI (Phase 5 dealt those
// first, and a biome scene on the camp's hex would be eaten by the arrival),
// no armed booby trap (trapOnArrival() runs first and would open the trap
// instead). Reservoir-picked, so every such hex is as likely as the next.
static void ncPlace() {
  uint32_t n = 0;
  NC.q = NC.r = -1;
  for (int r = 0; r < MAP_ROWS; r++)
    for (int c = 0; c < MAP_COLS; c++) {
      const HexCell& h = G.map[r][c];
      if (h.terrain != NCT_SCRUB || h.poi || (h.trap & TRAP_ARMED)) continue;
      if (esp_random() % (++n) == 0) { NC.q = (int16_t)c; NC.r = (int16_t)r; }
    }
  // %d only: ArduinoLog reads one character after the %.
  if (n) Log.notice("NC the Null Camp at (%d,%d), one of %d scrub hexes", (int)NC.q, (int)NC.r, (int)n);
  else   Log.warning("NC: no free Open Scrub hex -- no Null Camp");
}

// ── Init (wInit: boot, regen, and before a save is restored) ────────────────
static void ncInit() {
  memset(&NC, 0, sizeof(NC));
  ncPlace();
}

// The dawn block in tickGame(): it may hum at everyone again.
static void ncDawn() { memset(NC.hummed, 0, sizeof(NC.hummed)); }

// Read-and-clear: did the quest change since the last save?
static bool ncTakeSaveWanted() {
  bool w = NC.saveWanted;
  NC.saveWanted = false;
  return w;
}

// ── Scenes ──────────────────────────────────────────────────────────────────
static bool ncBusy() {
  for (int i = 0; i < MAX_PLAYERS; i++)
    if (encounters[i].active && encounters[i].nc) return true;
  return false;
}

static bool ncOpen(int pid, uint8_t part) {
  if (ncBusy()) return false;
  const char* json = encLoadFile(ENC_POOL_NC, part);
  if (!json) {
    Log.warning("NC stage %d: file will not load", (int)part);
    return false;
  }
  Player& p = G.players[pid];
  ActiveEncounter& enc = encounters[pid];
  enc = {};
  enc.active  = 1;
  enc.nc      = part;
  enc.encIdx  = part;
  enc.hexQ    = (uint8_t)p.q;
  enc.hexR    = (uint8_t)p.r;
  enc.depth   = 0;
  enc.terrain = ENC_POOL_NC;
  encEnterStartNode(json, enc);
  GameEvent ev = {};
  ev.type = EVT_ENC_START; ev.pid = (uint8_t)pid;
  ev.q = p.q; ev.r = p.r;
  ev.encNc = part;   // wire "nc"
  enqEvt(ev);
  Log.notice("NC stage %d opened pid=%d (%d,%d)", (int)part, pid, (int)p.q, (int)p.r);
  return true;
}

// Called by movePlayer() after VACANCY's check, surface steps only. Returns
// true when a scene opened under the survivor's feet.
static bool ncOnArrival(int pid) {
  Player& p = G.players[pid];
  if (!ncLive() || p.ll == 0 || p.depth || encounters[pid].active) return false;
  if (p.q == NC.q && p.r == NC.r) return ncOpen(pid, (uint8_t)(NC.stage + 1));
  if (!NC.hummed[pid]) {
    const int d = hexDistWrap(p.q, p.r, NC.q, NC.r);
    if (d <= NC_HUM_RANGE) {
      NC.hummed[pid] = 1;
      GameEvent ev = {}; ev.type = EVT_NC; ev.pid = (uint8_t)pid;
      ev.q = NC.q; ev.r = NC.r;
      ev.amt = NC_EV_HUM;
      ev.res = (uint8_t)d;
      ev.evWsId = p.wsClientId;
      enqEvt(ev);
    }
  }
  return false;
}

// encRunChoice() reached a terminal, non-escape node of a Null Camp scene:
// that stage is read, whatever the survivor then banks. Only the stage the
// camp is waiting on counts (ncOpen never opens another, so this is a guard).
static void ncPartRead(int pid) {
  const uint8_t part = encounters[pid].nc;
  if (!ncLive() || part != NC.stage + 1) return;
  NC.stage = part;
  Player& p = G.players[pid];
  const int pts = NC_STAGE_SCORE + (NC.stage >= NC_STAGES ? NC_DONE_SCORE : 0);
  p.score = (uint16_t)min((int)p.score + pts, 65535);
  GameEvent ev = {}; ev.type = EVT_NC; ev.pid = (uint8_t)pid;
  ev.q = NC.q; ev.r = NC.r;
  ev.amt = NC_EV_STAGE;
  ev.res = NC.stage;
  enqEvt(ev);
  NC.saveWanted = true;
  Log.notice("NC stage %d of %d read by pid=%d", (int)NC.stage, (int)NC_STAGES, pid);
}

// ── Wire ────────────────────────────────────────────────────────────────────
// ",\"nc\":{...}" in sync, the tick broadcast's world and /state -- with its
// own leading comma, so an overflow (0) leaves the JSON whole. st = stages
// read (3 = done). Always sent: the client draws it by the POI sight rule.
static int appendNcJson(char* buf, size_t cap) {
  int n = snprintf(buf, cap, ",\"nc\":{\"q\":%d,\"r\":%d,\"st\":%d}", (int)NC.q, (int)NC.r, (int)NC.stage);
  return (n < 0 || (size_t)n >= cap) ? 0 : n;
}

// ── Persistence (/save/nullcamp.bin) ────────────────────────────────────────
struct __attribute__((packed)) SaveNc {
  uint32_t magic;
  uint8_t  version;
  uint8_t  cols, rows;   // the map's; a file for another shape is ignored
  int16_t  q, r;
  uint8_t  stage;
};

// Inside saveGame()'s G.mutex hold (staged, save-stage.hpp). Small enough to
// write every time.
static void saveNcFile() {
  SaveOut f = saveOpen(SAVE_NC_F);
  if (!f) { Log.error("SD OPEN FAIL (write): %s", SAVE_NC_F); return; }
  SaveNc s = {};
  s.magic = NC_SAVE_MAGIC; s.version = 1;
  s.cols = (uint8_t)MAP_COLS; s.rows = (uint8_t)MAP_ROWS;
  s.q = NC.q; s.r = NC.r; s.stage = NC.stage;
  f.write((uint8_t*)&s, sizeof(s));
  f.close();
}

// Called by tryLoadSave() once map.bin has loaded. wInit() placed a camp on
// the map that was there before the load, so with no usable file -- a save
// from before the camp -- it is placed again, on the map that is there now.
static void loadNcFile() {
  SaveNc s;
  bool ok = false;
  if (SD.exists(SAVE_NC_F)) {
    File f = SD.open(SAVE_NC_F, FILE_READ);
    if (!f) Log.error("SD OPEN FAIL (read): %s", SAVE_NC_F);
    else { ok = f.read((uint8_t*)&s, sizeof(s)) == sizeof(s); f.close(); }
  }
  const bool site = ok && ((s.q == -1 && s.r == -1) ||
                           (s.q >= 0 && s.q < MAP_COLS && s.r >= 0 && s.r < MAP_ROWS));
  if (!ok || s.magic != NC_SAVE_MAGIC || s.version != 1 || s.cols != MAP_COLS || s.rows != MAP_ROWS ||
      !site || s.stage > NC_STAGES) {
    Log.notice("No usable %s: a fresh Null Camp", SAVE_NC_F);
    NC.stage = 0;
    ncPlace();
    return;
  }
  NC.q = s.q; NC.r = s.r; NC.stage = s.stage;
  Log.notice("SD READ: %s camp (%d,%d) stage=%d", SAVE_NC_F, (int)NC.q, (int)NC.r, (int)NC.stage);
}
