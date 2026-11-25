#pragma once
// ── Action handlers and game tick ─────────────────────────────────────────────
// Included from Esp32HexMapCrawl.ino after survival_state.hpp.
// Has access to all globals, constants, structs, and functions defined above it.

// ── Weather phase state machine ───────────────────────────────────────────────
// Called once per dawn (not per tick) so resting through days advances weather normally.
// Real-time floor: a day normally takes DAY_TICKS (5 real minutes), but it
// can end early the moment every connected player is resting — so a group
// spamming REST back-to-back could otherwise collapse days to seconds and
// cycle weather absurdly fast. lastWeatherChangeMs/weatherNextGapMs enforce
// a ~1.1-1.9 real-minute floor between actual phase changes regardless of how
// fast in-game days are flying by; the day-counter mechanic above still
// governs everything else (bad-weather streak, duration-in-days) untouched.
// Not persisted across reboot/load — same as lastQuakeMs — a slightly-early
// first change right after a fresh boot is a harmless edge case.
static uint32_t lastWeatherChangeMs = 0;
static uint32_t weatherNextGapMs    = 67500;
static void updateWeatherPhase() {
  if (G.weatherCounter > 0) { G.weatherCounter--; return; }

  if (lastWeatherChangeMs != 0 && millis() - lastWeatherChangeMs < weatherNextGapMs) {
    G.weatherCounter = 1;  // day-counter says "change now" — try again next dawn instead
    return;
  }

  // Accumulate the bad-weather streak — counted in *phase changes actually
  // evaluated*, not raw dawns.
  //
  // This used to increment at the top of the function, before both early
  // returns, so it counted every dawn including the many that bail out on
  // the real-time gap above. For a human at ~5-minute days that is one
  // increment per change and the two are identical. For anything faster it
  // is not: a bot fleet collapses a day to 3-5s while weatherNextGapMs holds
  // changes to 67-112s, so ~20-30 dawns elapse per change and the counter
  // blew past the cap every single time. Every transition was therefore
  // forced to CLEAR, which made the weather strictly alternate
  // clear -> one bad phase -> clear, and put every two-step state out of
  // reach entirely. WEATHER_CHEM is only reachable from WEATHER_STORM, so
  // chem storms could not occur at all — measured: 0 across 15 bot runs,
  // and the observed transitions contained no bad->bad pair of any kind.
  if (G.weatherPhase != WEATHER_CLEAR) G.badWeatherTicks++;

  static constexpr uint16_t BAD_WEATHER_CAP = 6; // max 6 bad phases in a row
  uint8_t next;
  if (G.badWeatherTicks >= BAD_WEATHER_CAP) {
    next = WEATHER_CLEAR;  // force clear once the bad-weather streak hits the cap
  } else {
    uint32_t roll = esp_random() % 100;
    next = G.weatherPhase;
    switch (G.weatherPhase) {
      // Plain mist is the common, everyday fog — rolls in out of clear
      // skies or after rain, usually just burns off, but can occasionally
      // thicken into the dangerous Strangle Fog. Strangle Fog itself only
      // arrives directly from clear skies or as a storm/chem cloud breaking
      // up — otherwise it mostly just resolves back to clear or rain.
      case WEATHER_CLEAR: next = (roll < 50) ? WEATHER_RAIN  : (roll < 70) ? WEATHER_STORM : (roll < 90) ? WEATHER_MIST : WEATHER_FOG; break;
      case WEATHER_RAIN:  next = (roll < 40) ? WEATHER_STORM : (roll < 75) ? WEATHER_CLEAR : WEATHER_MIST; break;
      case WEATHER_STORM:
        next = (roll < 30) ? WEATHER_CHEM : (roll < 55) ? WEATHER_RAIN : (roll < 80) ? WEATHER_CLEAR : WEATHER_FOG; break;
      case WEATHER_CHEM:
        next = (roll < 20) ? WEATHER_CLEAR : (roll < 45) ? WEATHER_STORM : (roll < 70) ? WEATHER_RAIN : WEATHER_FOG; break;
      case WEATHER_FOG:
        next = (roll < 50) ? WEATHER_CLEAR : (roll < 75) ? WEATHER_RAIN : WEATHER_STORM; break;
      case WEATHER_MIST:
        next = (roll < 60) ? WEATHER_CLEAR : (roll < 85) ? WEATHER_RAIN : WEATHER_FOG; break;
    }
  }

  if (next == WEATHER_CLEAR) G.badWeatherTicks = 0;

  // Every phase change hands back the chem-storm travel allowance — the dash
  // for cover is per storm, not per game. See movePlayer().
  for (int i = 0; i < MAX_PLAYERS; i++) G.players[i].chemMoves = 0;

  // A phase lasts (weatherCounter + 1) dawns, so scale the *duration in days*
  // -- not the raw counter -- to shorten the gap between weather events by 25%.
  uint16_t durDays = 1 + WEATHER_DUR_MIN[next] +
    (uint16_t)(esp_random() % (WEATHER_DUR_MAX[next] - WEATHER_DUR_MIN[next] + 1));
  durDays = (durDays * 3 + 2) / 4;          // -25%, rounded to nearest day
  if (durDays < 1) durDays = 1;
  G.weatherCounter = durDays - 1;
  G.weatherPhase      = next;
  lastWeatherChangeMs = millis();
  weatherNextGapMs    = 67500 + (esp_random() % 45001);  // 1.1-1.9 real minutes until the next one
  GameEvent ev = {}; ev.type = EVT_WEATHER;
  ev.q = (int16_t)next; ev.r = (int16_t)G.weatherCounter;
  enqEvt(ev);
}

// ── Quakes ─────────────────────────────────────────────────────────────────
// Occasional earthquake: ruptures a straight line of QUAKE_MIN_LEN..MAX_LEN
// hexes near a connected player, destroys any shelter caught on it, and
// levels any Settlement on the line to Open Scrub (terrain 9 -> 0; see
// TERRAIN_IMG_NAME / TERRAIN_NAME index order above). Mirrors mock-server/
// server.js's triggerQuake()/maybeTriggerQuake() closely enough that the
// wire message ("t":"ev","k":"quake",...) is byte-identical between the mock
// and the firmware. Built directly here rather than through GameEvent/
// enqEvt/drainEvents (the same way sendSync() hand-rolls its own JSON)
// because a variable-length cell list doesn't fit the fixed-size GameEvent
// struct without bloating every queued event for every other type.
static constexpr uint8_t  QUAKE_MIN_LEN     = 7;
static constexpr uint8_t  QUAKE_MAX_LEN     = 10;
// Was a 45s floor + 2%/tick roll — recurred roughly every 45-55 real seconds
// on average (near-instant near mountains), far too often for a dramatic,
// destructive one-off. Now a 3 min floor + 1%/tick roll averages out to
// roughly once every 3-3.5 real minutes (near mountains: ~3.05 min).
static constexpr uint32_t QUAKE_MIN_GAP_MS  = 180000;
static constexpr uint8_t  QUAKE_TRIGGER_PCT = 1;  // rolled once per tick (100 ms) once the gap has elapsed
static uint32_t lastQuakeMs = 0;

static inline bool isMountainous(int q, int r) {
  uint8_t t = G.map[r][q].terrain;
  return t == 7 || t == 8;  // Rolling Hills, Mountain
}

// Samples a few candidate start points around (refQ, refR) and prefers one
// that lands on Hills/Mountain — fault lines are drawn to real rough country
// instead of landing uniformly at random. Mirrors mock-server/server.js's
// pickQuakeOrigin().
static void pickQuakeOrigin(int16_t refQ, int16_t refR, int* outQ, int* outR) {
  int fallbackQ = 0, fallbackR = 0;
  for (uint8_t i = 0; i < 6; i++) {
    int q = wrapQ((int)refQ + (int)(esp_random() % 17) - 8);
    int r = wrapR((int)refR + (int)(esp_random() % 13) - 6);
    if (i == 0) { fallbackQ = q; fallbackR = r; }
    if (isMountainous(q, r)) { *outQ = q; *outR = r; return; }
  }
  *outQ = fallbackQ; *outR = fallbackR;
}

struct QuakeResult {
  bool    fired;
  uint8_t len;
  int16_t cellQ[QUAKE_MAX_LEN], cellR[QUAKE_MAX_LEN];
  uint8_t destroyedCount;
  int16_t destQ[QUAKE_MAX_LEN], destR[QUAKE_MAX_LEN];
  uint8_t convertedCount;
  int16_t convQ[QUAKE_MAX_LEN], convR[QUAKE_MAX_LEN];
};

// Walks a straight fault line from (refQ, refR) ± a random offset in a random
// hex direction, clearing G.map[...].shelter and leveling any Settlement to
// Open Scrub on anything it crosses. Call while holding G.mutex — out.fired's
// JSON is broadcast by the caller after releasing it (see tickGame()).
static void triggerQuake(int16_t refQ, int16_t refR, QuakeResult& out) {
  uint8_t len = QUAKE_MIN_LEN + (uint8_t)(esp_random() % (QUAKE_MAX_LEN - QUAKE_MIN_LEN + 1));
  uint8_t dir = (uint8_t)(esp_random() % 6);
  int q, r;
  pickQuakeOrigin(refQ, refR, &q, &r);

  out.len = len;
  out.destroyedCount = 0;
  out.convertedCount = 0;
  for (uint8_t i = 0; i < len; i++) {
    int cq = wrapQ(q), cr = wrapR(r);
    out.cellQ[i] = (int16_t)cq;
    out.cellR[i] = (int16_t)cr;
    HexCell& cell = G.map[cr][cq];
    if (cell.shelter) {
      cell.shelter = 0;
      out.destQ[out.destroyedCount] = (int16_t)cq;
      out.destR[out.destroyedCount] = (int16_t)cr;
      out.destroyedCount++;
    }
    if (cell.terrain == 9) {  // Settlement -> Open Scrub
      cell.terrain = 0;
      out.convQ[out.convertedCount] = (int16_t)cq;
      out.convR[out.convertedCount] = (int16_t)cr;
      out.convertedCount++;
    }
    q += DQ[dir]; r += DR[dir];
  }
  out.fired = true;
  lastQuakeMs = millis();
}

// Rolls a chance (once the cooldown has elapsed) to rupture a fault line near
// a connected player. Call once per tick while holding G.mutex. Standing near
// Hills/Mountain makes it several times more likely — real fault country, not
// a uniform roll anywhere on the map — mirroring the mock's maybeTriggerQuake().
static void maybeTriggerQuake(QuakeResult& out) {
  if (millis() - lastQuakeMs < QUAKE_MIN_GAP_MS) return;
  uint8_t candidates[MAX_PLAYERS], n = 0;
  int8_t  nearMountainIdx = -1;
  for (uint8_t i = 0; i < MAX_PLAYERS; i++) {
    if (!G.players[i].connected) continue;
    candidates[n++] = i;
    if (nearMountainIdx < 0 && isMountainous(G.players[i].q, G.players[i].r)) nearMountainIdx = (int8_t)i;
  }
  if (n == 0) return;
  uint8_t chancePct = (nearMountainIdx >= 0) ? (uint8_t)(QUAKE_TRIGGER_PCT * 3) : QUAKE_TRIGGER_PCT;
  if ((esp_random() % 100) >= chancePct) return;
  Player& ref = (nearMountainIdx >= 0) ? G.players[nearMountainIdx] : G.players[candidates[esp_random() % n]];
  triggerQuake(ref.q, ref.r, out);
}

// Builds and broadcasts the quake's JSON. Call OUTSIDE G.mutex (does WS I/O),
// mirroring how saveGame() is deferred until after tickGame() releases it.
static void broadcastQuake(const QuakeResult& q) {
  char buf[768];
  int len = snprintf(buf, sizeof(buf), "{\"t\":\"ev\",\"k\":\"quake\",\"cells\":[");
  for (uint8_t i = 0; i < q.len; i++)
    len += snprintf(buf + len, sizeof(buf) - len, "%s{\"q\":%d,\"r\":%d}",
                     i ? "," : "", (int)q.cellQ[i], (int)q.cellR[i]);
  len += snprintf(buf + len, sizeof(buf) - len, "],\"destroyed\":[");
  for (uint8_t i = 0; i < q.destroyedCount; i++)
    len += snprintf(buf + len, sizeof(buf) - len, "%s{\"q\":%d,\"r\":%d}",
                     i ? "," : "", (int)q.destQ[i], (int)q.destR[i]);
  len += snprintf(buf + len, sizeof(buf) - len, "],\"converted\":[");
  for (uint8_t i = 0; i < q.convertedCount; i++)
    len += snprintf(buf + len, sizeof(buf) - len, "%s{\"q\":%d,\"r\":%d}",
                     i ? "," : "", (int)q.convQ[i], (int)q.convR[i]);
  len += snprintf(buf + len, sizeof(buf) - len, "]}");
  ws.textAll(buf, len);
  Log.notice("EVT quake len=%d destroyed=%d converted=%d start=(%d,%d)",
             (int)q.len, (int)q.destroyedCount, (int)q.convertedCount, (int)q.cellQ[0], (int)q.cellR[0]);
  char lb[48];
  if (q.convertedCount > 0)
    snprintf(lb, sizeof(lb), "The earth heaves. %d settlement%s falls.",
             (int)q.convertedCount, q.convertedCount > 1 ? "s" : "");
  else if (q.destroyedCount > 0)
    snprintf(lb, sizeof(lb), "The earth heaves. %d shelter%s lost.",
             (int)q.destroyedCount, q.destroyedCount > 1 ? "s" : "");
  else
    snprintf(lb, sizeof(lb), "The earth heaves. Nothing stays put.");
  k10LogAdd(lb, -1, TONE_ILL, GLY_QUAKE);
  fxCue(FXK_QUAKE, -1, lb);   // KRRAKK, and the glass cracks (ui-fx.hpp)
  k10Play(MOTIF_DISTANT_THUD);
}

// ── Game tick (Core 1) ────────────────────────────────────────────────────────
// ── Dread publisher (Core 1) ────────────────────────────────────────────────
// Fills g_dread (Esp32HexMapCrawl.ino) with the party-and-threat half of the
// LED story. Called once per tick from inside tickGame()'s G.mutex hold, so it
// touches G/W/W_hex freely and never contends with the 10 Hz lamp loop that
// reads the result. It lives here rather than in ui-leds.hpp because that
// header is included before world-system.hpp and cannot see W at all, and
// rather than in world-system.hpp because effectiveMaxLL() is only declared
// once inventory_items.hpp has been pulled in.
//
// Everything is normalised to 0-255 "how bad is it", worst-case across the
// party rather than averaged: the board is a shared display with no focused
// survivor (the road screen draws the whole party), so the lamps speak for the
// party as a whole, and one survivor bleeding out must not be averaged away
// by five healthy ones.
static constexpr int     DREAD_FW_FULL    = 6;   // a full food/water track
static constexpr int     DREAD_RAD_MAX    = 10;  // radiation ceiling (applyItem clamp)
static constexpr int     DREAD_FIRE_R     = 4;   // how far out a fire glow reads
static constexpr uint8_t DREAD_DOOM_FLOOR = 24;  // "aware but far" floor

static void publishDread() {
  DreadSnapshot d = {};

  // Threat clock: a band for the discrete beats (the strip changes character
  // at each threshold) plus a smooth 0-255 ramp, so the drift between bands
  // is visible on a lamp instead of arriving as four sudden steps.
  d.tcLevel  = (G.threatClock >= TC_THRESHOLD_D) ? 4 :
               (G.threatClock >= TC_THRESHOLD_C) ? 3 :
               (G.threatClock >= TC_THRESHOLD_B) ? 2 :
               (G.threatClock >= TC_THRESHOLD_A) ? 1 : 0;
  d.tcWeight = (uint8_t)min(255, (int)G.threatClock * 255 / (int)TC_THRESHOLD_D);

  int nearestFire = 99;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    const Player& p = G.players[i];
    if (!p.connected) continue;
    d.connected++;
    if (encounters[i].active) d.encActive = true;
    if (p.depth) { d.under++; continue; }   // below ground; the sky is not their problem

    uint8_t maxLL = effectiveMaxLL(i);
    if (maxLL) {
      int shortfall = (int)(maxLL - min(p.ll, maxLL)) * 255 / (int)maxLL;
      if (shortfall > (int)d.attrition) d.attrition = (uint8_t)shortfall;
    }
    if (p.ll == 0) d.downed++;

    if (p.food < DREAD_FW_FULL)
      d.hunger = (uint8_t)max((int)d.hunger,
                              (DREAD_FW_FULL - (int)p.food) * 255 / DREAD_FW_FULL);
    if (p.water < DREAD_FW_FULL)
      d.thirst = (uint8_t)max((int)d.thirst,
                              (DREAD_FW_FULL - (int)p.water) * 255 / DREAD_FW_FULL);

    int rad = min((int)p.radiation, DREAD_RAD_MAX) * 255 / DREAD_RAD_MAX;
    if (rad > (int)d.radLoad) d.radLoad = (uint8_t)rad;

    // A major wound counts double; four weighted points saturates the lamp.
    int wl = min(255, ((int)p.wounds[WOUND_MINOR] + 2 * (int)p.wounds[WOUND_MAJOR]) * 64);
    if (wl > (int)d.woundLoad) d.woundLoad = (uint8_t)wl;

    // Nearest fire to anyone on the surface. A small window around each
    // survivor, not a whole-map scan: this runs every tick and only the
    // near field can legibly glow on a three-lamp strip anyway.
    for (int dr = -DREAD_FIRE_R; dr <= DREAD_FIRE_R; dr++) {
      for (int dq = -DREAD_FIRE_R; dq <= DREAD_FIRE_R; dq++) {
        int nq = wrapQ(p.q + dq), nr = wrapR(p.r + dr);
        if (!W_hex[nr][nq].fire) continue;
        int dist = hexDistWrap(p.q, p.r, (int16_t)nq, (int16_t)nr);
        if (dist < nearestFire) nearestFire = dist;
      }
    }
  }
  d.allUnder = (d.connected > 0 && d.under == d.connected);
  if (nearestFire <= DREAD_FIRE_R)
    d.fireClose = (uint8_t)((DREAD_FIRE_R - nearestFire) * 255 / DREAD_FIRE_R);

  // Creeping Doom. Below awareness 51 it is wandering, not hunting
  // (resolveProximity() in world-system.hpp returns early under 51), so the
  // lamps stay quiet - the sonar has to mean something when it starts. Once
  // it is hunting, distance to the nearest survivor drives the pulse rate in
  // ui-leds.hpp. Outside the detection radius an aware Doom still leaves a
  // faint floor, so "it is out there and it knows" reads differently from
  // "it has lost you". Players in the tunnels are not counted: the Doom
  // cannot follow them down, and the lamps should say so.
  d.doomAware = W.creepingDoom.awareness;
  if (d.doomAware >= 51) {
    int radius = (int)doomDetectionRadius();
    int best   = 99;
    for (int i = 0; i < MAX_PLAYERS; i++) {
      const Player& p = G.players[i];
      if (!p.connected || p.depth) continue;
      int dist = hexDistWrap(p.q, p.r, W.creepingDoom.q, W.creepingDoom.r);
      if (dist < best) best = dist;
    }
    if (best <= radius && radius > 0)
      d.doomClose = (uint8_t)max((int)DREAD_DOOM_FLOOR, (radius - best) * 255 / radius);
    else if (best < 99)
      d.doomClose = DREAD_DOOM_FLOOR;
  }

  memcpy((void*)&g_dread, &d, sizeof(d));

  // The carnival follows the caravan: how close it is to the nearest survivor
  // on the surface, for the sound engine's composer (ui-audio.hpp). Six hexes
  // out it is a rumour on the wind; on the same hex the band is in your face.
  int carBest = 99;
  if (W.caravan.active) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
      const Player& p = G.players[i];
      if (!p.connected || p.depth) continue;
      int dist = hexDistWrap(p.q, p.r, W.caravan.q, W.caravan.r);
      if (dist < carBest) carBest = dist;
    }
  }
  g_sndCaravanNear = (carBest <= 6) ? (uint8_t)(255 - carBest * 36) : 0;
}

static void tickGame() {
  if (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
  G.tickId++;

  // ── Day cycle: advance dayTick; trigger Dawn when full day elapses ──────
  G.dayTick++;

  // ── Early dusk: if all connected players are resting, end day immediately ──
  bool allResting = false;
  int connCount = 0;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (G.players[i].connected) {
      connCount++;
      if (!G.players[i].resting) {
        allResting = false;
        break;
      }
      allResting = true;
    }
  }

  bool dawnOccurred = false;
  bool groundAged   = false;
  if (G.dayTick >= DAY_TICKS || (connCount > 0 && allResting)) {
    G.dayTick = 0;
    G.dayCount = (G.dayCount >= DAYS_PER_YEAR) ? 1 : G.dayCount + 1;   // 365 -> day 1
    dawnOccurred = true;
    // Force-abort any active encounters at dawn.  Involuntary, so no TC
    // increment and the POI goes back on the hex for another visit.
    for (int i = 0; i < MAX_PLAYERS; i++) {
      if (!encounters[i].active) continue;
      endEncounter(i, ENC_END_DAWN, /*restorePoi=*/true);
    }
    // VACANCY: another house checks in -- only with somebody here to see it.
    vacDawn(connCount > 0);
    // RUNAWAY SCIENCE: Gaunt may call again, and a lost part grows back (lab.hpp).
    labDawn();
    // ONE-HAND BONNEY: run off yesterday, her fire is lit near another town (bonney.hpp).
    bonneyDawn();
    // THE NULL CAMP: it may hum at everyone again (nullcamp.hpp).
    ncDawn();
    duskCheck();    // end-of-day radiation Endure checks (R ≥ 7); enqueues EVT_DUSK
    updateWeatherPhase();  // advance weather once per game-day
    // Threat decays 1/day.  Without this the clock only ever climbs and every
    // encounter is permanently pinned at the +20 risk ceiling.
    if (G.threatClock > 0) G.threatClock--;
    dawnUpkeep();   // modifies player state, enqueues EVT_DAWN per connected player
    // Note: shelters are now permanent and persist across days
    // Piles and remains GROUND_AGE_DAYS old go back to the dust (inventory_items.hpp).
    groundAged = groundAgeOut();
    // Ghosts GHOST_DAYS old fade, and leave what they took (ghosts.hpp).
    // After the age-out, so a hoard dropped this dawn starts its own 30 days.
    if (ghostDawn()) groundAged = true;
    // A day off every Dshingus count, and old spots dry up (dshingus.hpp).
    // After the day count moved: a spot's age is taken off it.
    dshDawn();
  }

  // ── Daily-cost items waiting on fuel ────────────────────────────────────
  // A Motorbike that could not be fuelled at dawn starts the moment there is
  // fuel in the pack, and runs for the rest of the day (kickStartItems,
  // inventory_items.hpp). Not mid-scene: an encounter's choices may be
  // priced in the fuel it would burn.
  for (int pid = 0; pid < MAX_PLAYERS; pid++) {
    Player& p = G.players[pid];
    if (!p.connected || encounters[pid].active) continue;
    int8_t  ap0     = p.apLeft;
    uint8_t started = kickStartItems(pid);
    if (!started) continue;
    int s = 0;
    while (!(started & (1 << s))) s++;
    Log.notice("kick-start pid=%d item=%d ap %d->%d", pid, (int)p.equip[s], (int)ap0, (int)p.apLeft);
    GameEvent kev = {};
    kev.type          = EVT_REFUEL;
    kev.pid           = (uint8_t)pid;
    kev.res           = p.equip[s];                              // the first item that started
    kev.amt           = (uint8_t)max(0, p.apLeft - ap0);      // AP it brought
    kev.moveAP        = p.apLeft;
    kev.dawnUnfuelled = unfuelledMask(pid);                      // still dormant after this
    enqEvt(kev);
  }

  // ── Resource respawn ────────────────────────────────────────────────────────
  // The Understory's blight (ecology.hpp, ecoBlightMap): a surface hex with
  // visible mould on it loses its resource and grows none back. One hex is
  // eaten per tick (10/s) so a spreading wave can't flood the 64-slot event
  // queue or the clients' 8-deep socket queues; the rest wait a tick or two.
  // While the mould stays, an armed timer is held full, so the usual
  // RESPAWN_TICKS count starts only once it has died back. Surface only: the
  // tunnel board (G.tunnel) is never read here.
  const uint8_t* blight = ecoBlightMap();
  bool blightAte = false;
  for (int r = 0; r < MAP_ROWS; r++) {
    for (int c = 0; c < MAP_COLS; c++) {
      HexCell& cell = G.map[r][c];
      if (ecoBlightAt(blight, c, r)) {
        if (cell.resource != 0 && !blightAte) {
          Log.notice("eco blight ate res=%d amt=%d at (%d,%d)",
                     (int)cell.resource, (int)cell.amount, c, r);
          cell.respawnTimer = respawnTicksFor(cell.resource);
          cell.resource     = 0;
          cell.amount       = 0;
          ecoNoteEaten();
          // An rsp with res 0: every client clears the hex (network.js 'rsp').
          GameEvent rev = {};
          rev.type = EVT_RESPAWN; rev.q = (int16_t)c; rev.r = (int16_t)r;
          enqEvt(rev);
          blightAte = true;
        } else if (cell.resource == 0 && cell.respawnTimer > 0) {
          cell.respawnTimer = RESPAWN_TICKS;
        }
        continue;
      }
      if (cell.resource == 0 && cell.respawnTimer > 0) {
        if (--cell.respawnTimer == 0) {
          // Only a hex that lost food is armed (respawnTicksFor), and food is
          // what comes back -- if the terrain still carries animals. A flood
          // may have changed it since.
          if (!terrainGrowsFood(cell.terrain)) continue;
          cell.resource = RES_FOOD;
          cell.amount   = 1 + (uint8_t)(esp_random() % 3);
          GameEvent rev = {};
          rev.type = EVT_RESPAWN; rev.q = (int16_t)c; rev.r = (int16_t)r;
          rev.res  = cell.resource; rev.amt = cell.amount;
          enqEvt(rev);
        }
      }
    }
  }

  // ── Downed underground ────────────────────────────────────────
  // Anything can down a survivor -- dusk, dawn, an encounter hazard, the
  // world system. Rather than remember to surface them at each of those
  // eight EVT_DOWNED sites (and forget it at the ninth), sweep for it once
  // here: downed + underground means haul them up to their hatch, because
  // apLeft is zeroed on downing and the bad air keeps ticking.
  for (int pid = 0; pid < MAX_PLAYERS; pid++) {
    Player& p = G.players[pid];
    if (p.connected && p.depth && p.ll == 0) surfacePlayer(pid);
  }

  // ── Chem-storm per-tick hazard ────────────────────────────────────────────
  // The design rule, plainly: **cover keeps you safe, the open kills you.**
  // Chem is the one hazard that is entirely answerable — there is no roll to
  // lose and no bad luck to eat, only the question of whether you got under
  // something before it arrived. So ANY shelter is full immunity, not a
  // discount, alongside Settlement, Broken Urban and the bunker tunnels.
  //
  // A basic shelter used to merely halve the rate, which made cover a way to
  // die slower rather than a way to live, and left the player with no action
  // that actually resolved the threat.
  //
  // CHEM_TICK_RATE stays as tuned: a survivor caught in the open on the worst
  // terrain (intensity 1.0) loses about 1 LL per real minute (600 ticks), so
  // being caught out is a genuine emergency with a clear answer — run for
  // cover, or build it. Chem killed 6 of 15 survivors in the first runs after
  // it became reachable at all, every one of them a bot that never builds
  // shelter; that is the intended shape, not an overshoot.
  if (G.weatherPhase == WEATHER_CHEM) {
    static constexpr float CHEM_TICK_RATE = 1.0f / 600.0f;
    for (int pid = 0; pid < MAX_PLAYERS; pid++) {
      Player& p = G.players[pid];
      // Inside a scene is under cover, as for every other weather hazard
      // (world-system.hpp): a chem death here left the scene running on a
      // seat EVT_DOWNED had already freed.
      if (!p.connected || (p.ll == 0) || encounters[pid].active) continue;
      if (p.depth) continue;   // weather does not reach the bunker tunnels
      uint8_t t = G.map[p.r][p.q].terrain;
      if (t >= NUM_TERRAIN) t = 0;
      if (t == 9 || TERRAIN_IS_RUINS[t]) continue;
      if (G.map[p.r][p.q].shelter >= 1) continue;   // any cover is full cover
      if (inOasis(p)) continue;                     // and so is the canopy (docs/forest-oasis.md)
      float prob = WEATHER_INTENSITY[WEATHER_CHEM][t] * CHEM_TICK_RATE;
      if (esp_random() < (uint32_t)(prob * 0xFFFFFFFFul)) {
        if (p.ll > 0) {
          p.ll--; ledFlash(0, 100, 0); k10Play(MOTIF_ACID_DRIP);
          ecoNoteHurt(pid, DC_CHEM);   // a chem burn is an injury: the daisies seed here (ecology.hpp)
          GameEvent dmg = {}; dmg.type = EVT_DAMAGE; dmg.pid = (uint8_t)pid;
          dmg.amt = 1; dmg.res = DC_CHEM; dmg.actNewLL = p.ll; enqEvt(dmg);
        }
        if (p.ll == 0) {
          p.apLeft = 0;
          GameEvent dev = {}; dev.type = EVT_DOWNED; dev.pid = (uint8_t)pid;
          dev.res = DC_CHEM;
          dev.evWsId = p.wsClientId; enqEvt(dev);
        }
      }
    }
  }

  // ── Strangle Fog per-tick hazard ──────────────────────────────────────────
  // Fog costs you two different ways: AP bleeds away steadily (turned around,
  // fighting through it — no LED/sound cue, it'd be constant noise at this
  // cadence) while LL loss is far rarer, a real but occasional risk of
  // getting properly lost rather than a steady bleed like chem's.
  // FOG_AP_TICK_RATE ~= 1 AP lost per 30s of full exposure on the worst
  // terrain — enough to strand a lingering survivor well before a 300s day
  // is out. FOG_LL_TICK_RATE ~= 1 LL per 3 real minutes at worst, rarely more
  // than 1 LL across a whole day spent in it. Same shelter/terrain immunity
  // shape as chem: basic shelter halves both, improved shelter/Settlement/
  // Broken Urban are immune.
  if (G.weatherPhase == WEATHER_FOG) {
    static constexpr float FOG_AP_TICK_RATE = 1.0f / 300.0f;
    static constexpr float FOG_LL_TICK_RATE = 1.0f / 1800.0f;
    for (int pid = 0; pid < MAX_PLAYERS; pid++) {
      Player& p = G.players[pid];
      if (!p.connected || (p.ll == 0) || encounters[pid].active) continue;   // under cover, as chem
      if (p.depth) continue;   // weather does not reach the bunker tunnels
      uint8_t t = G.map[p.r][p.q].terrain;
      if (t >= NUM_TERRAIN) t = 0;
      if (t == 9 || TERRAIN_IS_RUINS[t]) continue;
      uint8_t shelter = G.map[p.r][p.q].shelter;
      if (shelter >= 2) continue;
      if (inOasis(p)) continue;   // the fog does not get in under the canopy: no AP, no LL
      float intensity = WEATHER_INTENSITY[WEATHER_FOG][t];
      float apProb = intensity * FOG_AP_TICK_RATE;
      float llProb = intensity * FOG_LL_TICK_RATE;
      if (shelter == 1) { apProb *= 0.5f; llProb *= 0.5f; }
      if (p.apLeft > 0 && esp_random() < (uint32_t)(apProb * 0xFFFFFFFFul)) {
        p.apLeft--;
      }
      if (esp_random() < (uint32_t)(llProb * 0xFFFFFFFFul)) {
        if (p.ll > 0) {
          p.ll--; ledFlash(30, 55, 40); k10Play(MOTIF_CREEPING_RUST);
          GameEvent dmg = {}; dmg.type = EVT_DAMAGE; dmg.pid = (uint8_t)pid;
          dmg.amt = 1; dmg.res = DC_FOG; dmg.actNewLL = p.ll; enqEvt(dmg);
        }
        if (p.ll == 0) {
          p.apLeft = 0;
          GameEvent dev = {}; dev.type = EVT_DOWNED; dev.pid = (uint8_t)pid;
          dev.res = DC_FOG;
          dev.evWsId = p.wsClientId; enqEvt(dev);
        }
      }
    }
  }

  // ── World system (Caravan/Fire/Creeping Doom) ─────────────────────────────
  // Ticks on its own slower clock — see docs/world-system-spec.md. Still
  // inside G.mutex: entity state (W/W_hex) is read/written the same as
  // G.map/G.players. Order is load-bearing:
  //  - Doom reads tracks BEFORE decayTracks() so single-action heat is still
  //    smellable this tick (spec's tick-order note).
  //  - Fire damage is resolved against THIS tick's fresh intensity before
  //    spreadFire() decays it — otherwise a hex lightning/Doom just set to 2
  //    would already read as 1 (below the damage threshold) by the time
  //    anyone checked it.
  //  - Caravan trade prompt runs last, after the caravan has actually moved
  //    to its new hex.
  if (G.tickId % WORLD_TICK_INTERVAL == 0) {
    tickCreepingDoom();
    tickDoomGathering();    // after the move: a crowd raises it wherever it is, scent or not
    decayTracks();
    maybeIgniteLightning();
    resolveFireDamage();
    resolveDoomProximity();
    tickDoomTaunts();       // after the act event, so the voice follows the damage
    tickDoomAudio();        // and the ostinato last — effect, voice, then the sound of it still being there
    tickTunnelTaunts();     // the other voice: second thoughts, for anyone camped in a bare corridor
    spreadFire();
    maybeTriggerFlashFlood();
    spreadFlood();
    tickCaravan();
    resolveCaravanProximity();
    tickKane();             // Machine Gun Kane: asks, fires, drives on, camps at dusk (kane.hpp)
    tickVacancy();          // VACANCY: a quake or a falling sky got to the town first (vacancy.hpp)
    tickGhosts();           // ghosts ride, drift, take hold and feed (ghosts.hpp)
  }
  // His camp or his arc moved on: catch it in a save, like dawn does.
  const bool kaneSave = kaneTakeSaveWanted();
  const bool vacSave  = vacTakeSaveWanted();   // a house checked in, or the town fell
  const bool labSave  = labTakeSaveWanted();   // a lost part of Gaunt's grew back
  const bool ghostSave = ghostTakeSaveWanted();   // a ghost rose, took hold, let go or faded
  const bool dshSave  = dshTakeSaveWanted();   // somebody caught the Dshingus, or left a spot
  const bool bonSave  = bonneyTakeSaveWanted();   // Bonney's fire was lit somewhere new

  // ── Quakes ───────────────────────────────────────────────────────────────
  // Checked every tick (like the mock), not gated behind dawnOccurred — an
  // earthquake is an independent hazard, not tied to the weather/day cycle.
  QuakeResult quakeResult = {};
  maybeTriggerQuake(quakeResult);

  publishDread();   // refresh the LED dread snapshot while we still hold the mutex

  xSemaphoreGive(G.mutex);
  if (groundAged) broadcastGroundUpdate(-1, -1, "aged");  // takes the mutex itself
  if (dawnOccurred || kaneSave || vacSave || ghostSave || labSave || dshSave || bonSave) requestSave();  // the Saver task writes it -- SD writes are slow
  if (quakeResult.fired) broadcastQuake(quakeResult);  // WS I/O — outside mutex too
}

// ── §5 Per-action handlers ────────────────────────────────────────────────────
// Each function is called while holding G.mutex.  Writes result into ev.

static void doForage(int pid, uint8_t terr, GameEvent& ev) {
  Player& p  = G.players[pid];
  uint8_t dn = TERRAIN_FORAGE_DN[terr];
  // FORAGE is deliberately NOT capped by tokenRoomFor(): you can always feed
  // yourself, and the overflow is priced by the encumbrance penalty in
  // effectiveAP() rather than refused.  Capping it here meant a pack full of
  // scrap could starve a survivor through a button that did nothing and said
  // nothing -- the bot harness livelocked on exactly that.  SCAVENGE, which
  // is loot rather than survival, does keep the cap.
  if (!dn)              { ev.actWhy = ABW_TERRAIN; return; }
  if (p.apLeft < 2)  { ev.actWhy = ABW_NO_AP;   return; }
  spendAP(p, 2);
  CheckResult cr = resolveCheck(pid, SK_FORAGE, dn, 0);
  ev.actDn  = dn; ev.actTot = (int8_t)cr.total;
  broadcastCheck(pid, SK_FORAGE, cr);
  if (cr.total >= (int)dn - 1) {
    bool partial = (cr.total < (int)dn);
    // Open Scrub + Rust Forest are the rich land hexes → 3 food, others → 2.
    // Keep data/game-data.js TERRAIN desc text in step with these numbers.
    uint8_t yield = (terr == 0 || terr == 2) ? 3 : 2;
    // Compound Bow doubles food yield on land hexes (not the river).
    if (terr != 11 && hasNarrativeParam(pid, NAR_LAND_FORAGE))  yield = (uint8_t)min((int)yield * 2, 99);
    // Fishing Pole doubles yield on River Channel.
    if (terr == 11 && hasNarrativeParam(pid, NAR_RIVER_FORAGE)) yield = (uint8_t)min((int)yield * 2, 99);
    // A partial always comes in strictly under a clean success.
    if (partial) yield = (uint8_t)max(1, (int)yield - 1);
    yield       = ghostTithe(pid, 1, yield);   // a ghost riding them takes its third (ghosts.hpp)
    p.inv[1]    = (uint8_t)min((int)p.inv[1] + yield, 99);
    ev.actFoodD = (int8_t)yield;
    addScore(p, ev, partial ? 1 : 3);
    ev.actOut   = partial ? AO_PARTIAL : AO_SUCCESS;
  } else {
    ev.actOut = AO_FAIL;
  }
}

static void doWater(int pid, uint8_t terr, int apParam, GameEvent& ev) {
  Player& p = G.players[pid];
  // Uncapped for the same reason as FORAGE: drinking is survival, and the
  // overflow is paid for in encumbrance, not refused.
  if (!TERRAIN_HAS_WATER[terr]) { ev.actWhy = ABW_TERRAIN; return; }
  if (p.apLeft < 1)          { ev.actWhy = ABW_NO_AP;   return; }
  int spend = max(1, min(3, min(apParam, (int)p.apLeft)));
  spendAP(p, spend);
  const uint8_t kept = ghostTithe(pid, 0, (uint8_t)spend);   // a ghost riding them takes its third (ghosts.hpp)
  p.inv[0]     = (uint8_t)min((int)p.inv[0] + kept, 99);
  ev.actWatD   = (int8_t)kept;
  addScore(p, ev, spend);
  ev.actOut    = AO_SUCCESS;
}

static void doScav(int pid, uint8_t terr, GameEvent& ev) {
  Player& p  = G.players[pid];
  uint8_t dn = TERRAIN_SALVAGE_DN[terr];
  if (!dn)             { ev.actWhy = ABW_TERRAIN; return; }
  if (p.apLeft < 2) { ev.actWhy = ABW_NO_AP;   return; }
  // Salvage is loot, not survival, so this one IS bound by the pack size --
  // and says so, because "my pack is full of scrap" is not visible from the
  // SCAVENGE button the way "there is nothing to salvage here" is.
  if (tokenRoomFor(p) <= 0) { ev.actWhy = ABW_PACK_FULL; return; }
  spendAP(p, 2);
  if (TERRAIN_IS_RUINS[terr] && G.threatClock < 20) {
    G.threatClock++;
  }
  CheckResult cr = resolveCheck(pid, SK_SCAVENGE, dn, 0);
  ev.actDn = dn; ev.actTot = (int8_t)cr.total;
  broadcastCheck(pid, SK_SCAVENGE, cr);
  if (cr.total >= (int)dn - 1) {
    bool    partial    = (cr.total < (int)dn);
    uint8_t scrapYield = 2;
    // Portable Forge doubles scrap yield on scavenge
    if (hasNarrativeParam(pid, NAR_SCAV_DOUBLE)) scrapYield = 4;
    // A partial always comes in strictly under a clean success, and never
    // more than the pack can still hold.
    if (partial) scrapYield = (uint8_t)max(1, (int)scrapYield / 2);
    scrapYield   = (uint8_t)min((int)scrapYield, tokenRoomFor(p));
    scrapYield   = ghostTithe(pid, 4, scrapYield);   // a ghost riding them takes its third (ghosts.hpp)
    p.inv[4]     = (uint8_t)min((int)p.inv[4] + scrapYield, 99);
    ev.actScrapD = scrapYield;
    addScore(p, ev, partial ? 2 : 5);
    ev.actOut    = partial ? AO_PARTIAL : AO_SUCCESS;
  } else {
    ev.actOut = AO_FAIL;
  }
}

// Treat.  Two jobs, checked in this order:
//   1. A major wound.  The Medic (archetype 2) may close one anywhere — that
//      is the archetype's trait; everyone else must be standing in a
//      Settlement.  Costs 2 AP + 1 Medicine and rolls Endure vs TREAT_DN.  On
//      a partial the major wound is downgraded to a minor one rather than
//      cleared outright.
//   2. No major wound.  In a Settlement anyone may spend 1 Medicine + 1 AP to
//      restore 1 Life Level, no roll.  This is medicine's everyday sink; the
//      Medic's field privilege stays wound-only, so a Medic outside a
//      Settlement with nothing to stitch is refused on terrain.
// Either job can be done for someone else on your hex ({"a":2,"to":PID},
// docs/team-play.md). The patient's wounds and LL decide which job it is;
// everything else is the treater's: the AP, the Medicine, the Medic
// privilege, the Endure roll and the score. A teammate who needs patching is
// a reason to keep the Medic close, and medicine is worth carrying for others.
static void doTreat(int pid, int tgt, uint8_t terr, GameEvent& ev) {
  Player& p  = G.players[pid];   // the one doing the work, and paying for it
  Player& pt = G.players[tgt];   // the patient -- p itself unless "to" named a teammate
  ev.actTgt  = (uint8_t)tgt;
  bool isMedic      = (p.archetype == 2);
  bool inSettlement = (terr == 9);
  if (!isMedic && !inSettlement)  { ev.actWhy = ABW_ARCHETYPE;  return; }
  if (pt.wounds[WOUND_MAJOR] == 0) {
    if (!inSettlement)                 { ev.actWhy = ABW_TERRAIN;    return; }
    if (pt.ll >= effectiveMaxLL(tgt))  { ev.actWhy = ABW_NOT_NEEDED; return; }
    if (p.inv[3] == 0)                 { ev.actWhy = ABW_NO_RES;     return; }
    if (p.apLeft < 1)               { ev.actWhy = ABW_NO_AP;      return; }
    spendAP(p, 1);
    p.inv[3]--;
    pt.ll++;
    ev.actMedD   = -1;
    ev.actLLD    = 1;
    addScore(p, ev, 1);
    ev.actOut    = AO_SUCCESS;
    ev.actWndMin = pt.wounds[WOUND_MINOR];
    ev.actWndMaj = pt.wounds[WOUND_MAJOR];
    return;
  }
  if (p.inv[3] == 0)               { ev.actWhy = ABW_NO_RES;     return; }
  if (p.apLeft < 2)             { ev.actWhy = ABW_NO_AP;      return; }
  spendAP(p, 2);
  p.inv[3]--;
  ev.actMedD = -1;
  CheckResult cr = resolveCheck(pid, SK_ENDURE, TREAT_DN, 0);
  ev.actDn = TREAT_DN; ev.actTot = (int8_t)cr.total;
  broadcastCheck(pid, SK_ENDURE, cr);
  if (cr.success) {
    healWound(pt, WOUND_MAJOR);
    addScore(p, ev, 6);
    ev.actOut = AO_SUCCESS;
  } else if (cr.total >= (int)TREAT_DN - 1) {
    // Partial: the major wound becomes a minor one.
    healWound(pt, WOUND_MAJOR);
    addWound(pt, WOUND_MINOR, 1);
    addScore(p, ev, 2);
    ev.actOut = AO_PARTIAL;
  } else {
    ev.actOut = AO_FAIL;
  }
  ev.actWndMin = pt.wounds[WOUND_MINOR];
  ev.actWndMaj = pt.wounds[WOUND_MAJOR];
}

// A settlement can bloom out of collaborative shelter-building — the reverse
// of triggerQuake() leveling a Settlement back to Open Scrub. Two triggers,
// both only checked the moment a shelter finishes as *improved*:
//   (a) 3+ connected players share the hex being built on
//   (b) the new improved shelter completes a triangle of 3 mutually-adjacent
//       improved shelters (a hex and two of its neighbours that are also
//       neighbours of each other)
// Either way every shelter involved is cleared and exactly one of the
// involved hexes becomes Settlement (terrain 9), chosen at random for (b).
// A multi-cell change doesn't fit the fixed-size GameEvent/enqEvt path any
// more than the quake's fault line does, so broadcastSettle() (below) hand-
// rolls its own JSON the same way broadcastQuake() does.
static constexpr int16_t SETTLEMENT_FOUND_BONUS = 20;

struct SettleResult {
  bool    fired;
  uint8_t removedCount;
  int16_t remQ[3], remR[3];   // hexes whose shelter was cleared
  int16_t settleQ, settleR;   // the hex that became Settlement
  uint8_t founders;           // bit per seat: everyone credited with founding it
};

// Surface only: founding a settlement needs three survivors actually stood
// on the hex, and an underground one only looks like they are there because
// their q/r is pinned to the hatch overhead.
static int countConnectedPlayersOn(int16_t q, int16_t r) {
  int n = 0;
  for (int i = 0; i < MAX_PLAYERS; i++)
    if (G.players[i].connected && !G.players[i].depth &&
        G.players[i].q == q && G.players[i].r == r) n++;
  return n;
}

// Founding is a party's work, so the credit is the party's (docs/team-play.md).
// Every survivor standing on one of the hexes the Settlement was raised from
// -- the hex itself for trigger (a), any of the three corners for (b) -- is a
// founder. The builder is added by the caller and scores through `ev` like
// any other action; everyone else gets the same bonus straight onto their
// score, which rides the state tick.
static uint8_t creditFounders(int builder, const int16_t* qs, const int16_t* rs, uint8_t n) {
  uint8_t mask = (uint8_t)(1u << builder);
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (i == builder || !G.players[i].connected || G.players[i].depth || G.players[i].ll == 0) continue;
    for (uint8_t k = 0; k < n; k++) {
      if (G.players[i].q != qs[k] || G.players[i].r != rs[k]) continue;
      G.players[i].score = (uint16_t)min((int)G.players[i].score + (int)SETTLEMENT_FOUND_BONUS, 65535);
      mask |= (uint8_t)(1u << i);
      break;
    }
  }
  return mask;
}

// Tests the two triangles hex (q,r) takes part in against each of its six
// neighbour pairs (d, d+1) — three mutually-adjacent hexes only ever meet at
// such a pair, so this is the complete check, not a heuristic.
static bool findShelterTriangle(int16_t q, int16_t r, int16_t triQ[3], int16_t triR[3]) {
  for (int d = 0; d < 6; d++) {
    int q1 = wrapQ(q + DQ[d]),           r1 = wrapR(r + DR[d]);
    int q2 = wrapQ(q + DQ[(d + 1) % 6]), r2 = wrapR(r + DR[(d + 1) % 6]);
    if (G.map[r1][q1].shelter >= 2 && G.map[r2][q2].shelter >= 2) {
      triQ[0] = q;            triR[0] = r;
      triQ[1] = (int16_t)q1;  triR[1] = (int16_t)r1;
      triQ[2] = (int16_t)q2;  triR[2] = (int16_t)r2;
      return true;
    }
  }
  return false;
}

// Build or upgrade the shelter on the current hex.
//   empty hex : 2+ scrap and 2+ AP → improved (2 scrap, 2 AP, +8);
//               otherwise basic (1 scrap, 1 AP, +4)
//   basic here: upgrade to improved only (2 scrap, 2 AP, +8)
//   improved  : nothing to build — blocked
//   Settlement: nothing to build — blocked (ABW_TERRAIN)
// A hex is never downgraded and a finished shelter never pays out twice.
// Keep data/ui-panels.js getShelterDesc() in step with these rules.
// settle.fired tells the caller whether to broadcastSettle() — see
// SettleResult above for why this can't just ride on ev.
static void doShelter(int pid, GameEvent& ev, SettleResult& settle) {
  Player&  p       = G.players[pid];
  uint8_t  current = G.map[p.r][p.q].shelter;
  settle.fired = false;
  // A Settlement is already the best cover there is (SV 3, immune to chem and
  // fog), so a tent on top bought nothing but a free +4/+8 -- and one thing it
  // should not: dawnUpkeep()'s "resting under a shelter suppresses ALL LL
  // loss" rule, which handed back the starvation immunity Settlements had
  // taken away. It also let a Settlement stand as a corner in
  // findShelterTriangle() and be "founded" a second time for the +20.
  if (G.map[p.r][p.q].terrain == 9) { ev.actWhy = ABW_TERRAIN; return; }
  // A forest oasis is already full cover (docs/forest-oasis.md), and a tent
  // there could only grow into a Settlement that stamps the grove out.
  if (oasisAt(p.q, p.r) && !p.depth) { ev.actWhy = ABW_NOT_NEEDED; return; }
  if (current >= 2) { ev.actWhy = ABW_NOT_NEEDED; return; }  // already improved
  if (p.inv[4] == 0) { ev.actWhy = ABW_NO_RES;     return; }  // no scrap
  uint8_t shelterType = (p.inv[4] >= 2 && p.apLeft >= 2) ? 2 : 1;
  if (current == 1 && shelterType < 2) { ev.actWhy = ABW_NO_RES; return; }  // can't afford the upgrade
  uint8_t apCost = shelterType;
  if (p.apLeft < (int8_t)apCost)    { ev.actWhy = ABW_NO_AP;  return; }
  spendAP(p, apCost);
  p.inv[4]                 = (uint8_t)max(0, (int)p.inv[4] - shelterType);
  G.map[p.r][p.q].shelter  = shelterType;
  int scoreD = (shelterType == 2) ? 8 : 4;

  if (shelterType == 2) {
    int16_t q = p.q, r = p.r;
    // A hatch hex must never be converted: bunkerHatches[] would still point
    // here while the terrain no longer reads as an entrance, leaving the shaft
    // below reachable only one way. Camping ON a hatch is fine -- the shelter
    // above already built -- it just can't grow into a Settlement.
    if (countConnectedPlayersOn(q, r) >= 3 && !isHatchTerrain(G.map[r][q].terrain)) {
      G.map[r][q].shelter  = 0;
      G.map[r][q].terrain  = 9;
      G.map[r][q].trap     = 0;   // a settlement is the one safe ground (traps.hpp)
      G.map[r][q].trapEnc  = 0;
      settle.fired         = true;
      settle.removedCount  = 1;
      settle.remQ[0] = q; settle.remR[0] = r;
      settle.settleQ = q; settle.settleR = r;
      settle.founders = creditFounders(pid, settle.remQ, settle.remR, 1);
      scoreD += SETTLEMENT_FOUND_BONUS;
    } else {
      int16_t triQ[3], triR[3];
      if (findShelterTriangle(q, r, triQ, triR)) {
        // Same rule as above: roll the settlement site off any hatch corner
        // rather than overwriting an entrance. All three corners being hatches
        // is impossible (HATCH_MIN_DIST keeps them far apart), so this always
        // lands on a legal hex.
        uint8_t pick = (uint8_t)(esp_random() % 3);
        for (uint8_t i = 0; i < 3; i++)
          if (isHatchTerrain(G.map[triR[pick]][triQ[pick]].terrain)) pick = (uint8_t)((pick + 1) % 3);
        for (uint8_t i = 0; i < 3; i++) G.map[triR[i]][triQ[i]].shelter = 0;
        G.map[triR[pick]][triQ[pick]].terrain = 9;
        G.map[triR[pick]][triQ[pick]].trap    = 0;   // safe ground, as above
        G.map[triR[pick]][triQ[pick]].trapEnc = 0;
        settle.fired        = true;
        settle.removedCount = 3;
        for (uint8_t i = 0; i < 3; i++) { settle.remQ[i] = triQ[i]; settle.remR[i] = triR[i]; }
        settle.settleQ = triQ[pick]; settle.settleR = triR[pick];
        settle.founders = creditFounders(pid, triQ, triR, 3);
        scoreD += SETTLEMENT_FOUND_BONUS;
      }
    }
  }

  addScore(p, ev, scoreD);
  ev.actOut    = AO_SUCCESS;
  ev.actCnd    = G.map[p.r][p.q].shelter;  // final truth: may have been cleared above,
                                            // which also keeps this from racing broadcastSettle()
  ev.actScrapD = -(int8_t)shelterType;
}

// Builds and broadcasts a newly-formed settlement's JSON, mirroring
// broadcastQuake(). Call OUTSIDE G.mutex (does WS I/O). Reuses the shelter/
// terrain field meanings the client already knows from the 'quake' handler.
static void broadcastSettle(const SettleResult& s) {
  char buf[256];
  int len = snprintf(buf, sizeof(buf), "{\"t\":\"ev\",\"k\":\"settle\",\"removed\":[");
  for (uint8_t i = 0; i < s.removedCount; i++)
    len += snprintf(buf + len, sizeof(buf) - len, "%s{\"q\":%d,\"r\":%d}",
                     i ? "," : "", (int)s.remQ[i], (int)s.remR[i]);
  len += snprintf(buf + len, sizeof(buf) - len, "],\"q\":%d,\"r\":%d,\"fd\":[",
                   (int)s.settleQ, (int)s.settleR);
  // Every founder's seat (creditFounders) -- each of them scored the bonus.
  bool firstF = true;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (!(s.founders & (1u << i))) continue;
    len += snprintf(buf + len, sizeof(buf) - len, firstF ? "%d" : ",%d", i);
    firstF = false;
  }
  len += snprintf(buf + len, sizeof(buf) - len, "],\"bonus\":%d}", (int)SETTLEMENT_FOUND_BONUS);
  ws.textAll(buf, len);
  Log.notice("EVT settle removed=%d settlement=(%d,%d) founders=%d",
             (int)s.removedCount, (int)s.settleQ, (int)s.settleR, (int)s.founders);
  k10LogAdd("A settlement takes root. Someone will stay.", -1, TONE_GOOD,
            GLY_SETTLE);
}

static void doSurvey(int pid, GameEvent& ev, char* survBuf, int survCap, int* survLen) {
  Player& p      = G.players[pid];
  bool    isScout = (p.archetype == 4);  // Scout: Survey costs 0 AP
  if (p.resting)                   { ev.actWhy = ABW_RESTING; return; }
  if (!isScout && p.apLeft < 1) { ev.actWhy = ABW_NO_AP;   return; }
  if (!isScout) {
    spendAP(p, 1);
  }
  // Per-hex cap: +2 pts first survey only; repeats still reveal terrain
  int  hexIdx        = (int)p.r * MAP_COLS + (int)p.q;
  bool alreadySurveyed = (p.surveyedMap[hexIdx / 8] >> (hexIdx % 8)) & 1;
  if (!alreadySurveyed) {
    p.surveyedMap[hexIdx / 8] |= (uint8_t)(1 << (hexIdx % 8));
    addScore(p, ev, 2);
  } else {
    ev.actScoreD = 0;  // already surveyed — no pts, still reveals terrain
  }
  ev.actOut = AO_SUCCESS;
  if (survBuf && survLen) {
    int visR; bool mr;
    playerVisParams(pid, &visR, &mr);
    *survLen = buildSurveyDisk(survBuf, survCap, p.q, p.r, visR, mr, pid);
  }
}

// Settle in for the night.  With a Fire Starter equipped, a basic shelter on
// this hex is banked up to an improved one for free (the actCnd field carries
// the new level so the client can redraw the hex).
static void doRest(int pid, GameEvent& ev) {
  Player& p = G.players[pid];
  if (p.resting) { ev.actWhy = ABW_RESTING; return; }  // already resting; prevent duplicate REST commands
  p.resting = true;  // mark as resting; if all players rest, day ends early
  // Fire Starter banks up the shelter you bed down in -- surface only. q/r are
  // pinned to the hatch while underground (tunnels.hpp), so without the depth
  // guard sleeping in a corridor would improve a shelter on the hex overhead.
  if (!p.depth) {
    HexCell& cell = G.map[p.r][p.q];
    if (cell.shelter == 1 && hasNarrativeParam(pid, NAR_FIRE_STARTER)) {
      cell.shelter = 2;
      ev.actCnd    = 2;
    }
  }
  dshOnRest(pid);   // the Dshingus may leave a spot where they lie (dshingus.hpp)
  ev.actOut = AO_SUCCESS;
}

// CRAFT: Settlement-only, 1 AP, deterministic — no skill roll. Requires the
// player to have already discovered recipeId via an encounter (see
// encounter_engine.hpp's "recipe" loot entries). applyRecipe() (in
// inventory_items.hpp) does the material/resource bookkeeping and confirms
// the output has somewhere to go before anything is consumed, so a blocked
// craft never costs AP or materials. Every AO_BLOCKED path names its reason
// in *why (a static string) so handleMsg_act can toast it back to the
// crafting client — the 'act' broadcast alone only says "blocked".
static void doCraft(int pid, uint8_t terr, uint8_t recipeId, GameEvent& ev, const char** why) {
  Player& p = G.players[pid];
  if (terr != TERRAIN_SETTLEMENT) { *why = "CRAFT requires a Settlement"; return; }
  if (p.apLeft < 1)            { *why = "Not enough AP";               return; }
  // recipeId is client-supplied — bound it before the shift (1u << 32+ is UB).
  if (!recipeId || recipeId > MAX_RECIPES)        { *why = "No such recipe";             return; }
  if (!(p.knownRecipes & (1u << (recipeId - 1)))) { *why = "You don't know that recipe"; return; }
  if (const char* blocked = applyRecipe(pid, recipeId)) { *why = blocked; return; }  // can't afford it / pack full
  spendAP(p, 1);
  ev.actOut    = AO_SUCCESS;
  ev.actRecipe = recipeId;
  addScore(p, ev, 2);
}

// ── §5 Action dispatcher ──────────────────────────────────────────────────────
// Call while holding G.mutex.  Enqueues EVT_ACTION.
// survBuf/survLen: optional out-param for SURVEY response (send to client directly).
// settleOut: out-param for a settlement founded by this action (only ACT_SHELTER
// can set it — caller zero-inits and broadcastSettle()s after releasing G.mutex).
// Returns true if the action succeeded (ev.actOut == AO_SUCCESS) — the only
// caller (handleMsg_act) uses this to know whether ACT_CRAFT actually
// mutated invType[]/invQty[]/knownRecipes and needs a targeted resync +
// saveGame().
// blockWhy: out-param naming why ACT_CRAFT was refused (static string; left
// untouched on success and for every other action) — handleMsg_act toasts it
// to the acting client.
// refuse: out-param set to a nack code (network-reply.hpp) when the action was
// refused outright, and left nullptr when it was carried out -- including a
// failed skill check, which spent AP and is not a refusal.
// treatTo: ACT_TREAT's patient -- a seat, or -1 for yourself (the "to" key).
static bool handleAction(int pid, uint8_t actType, int apParam, uint8_t recipeId,
                         int treatTo,
                         char* survBuf, int survCap, int* survLen,
                         SettleResult& settleOut, const char** blockWhy,
                         const char** refuse) {
  Player& p    = G.players[pid];
  // Read the hex off whichever board this survivor is standing on.
  uint8_t terr;
  if (p.depth) {
    terr = tunIn(p.tq, p.tr) ? G.tunnel[p.tr][p.tq].terrain : 15;
  } else {
    terr = (p.r < MAP_ROWS && p.q < MAP_COLS) ? G.map[p.r][p.q].terrain : 0;
  }
  if (terr >= NUM_TERRAIN) terr = 0;
  if (p.ll == 0) { *refuse = "downed"; return false; }  // no actions until respawn
  if (encounters[pid].active) { *refuse = "in_enc"; return false; }  // locked during active encounter
  // Underground, only the resource actions and REST make sense.
  // FORAGE self-blocks (TERRAIN_FORAGE_DN[14] is 0) and TREAT self-gates to
  // Medics, so those need no entry here. The three below must be refused
  // explicitly -- and SURVEY is the one that actually matters, because
  // doSurvey() writes p.surveyedMap[], which is sized for the 75x57 surface
  // map and would be indexed with tunnel coordinates.
  //
  // REST was on this list and is not any more: a bunker is somewhere you can
  // sleep, and it is the only cover on the map no weather reaches (dawnUpkeep
  // switches exposure off at depth). It is not free -- the same tick rolls
  // TUNNEL_REST_LL_PCT for bad air. Refusing it was also a live desync: the
  // #fab-rest-btn is not depth-gated, so the client lit its RESTING state and
  // the server never set p.resting, and the day would not end.
  // data/game-data.js actAvailable() mirrors this so the menu agrees.
  if (p.depth && (actType == ACT_SHELTER || actType == ACT_CRAFT ||
                  actType == ACT_SURVEY)) { *refuse = "underground"; return false; }

  GameEvent ev = {};
  ev.type    = EVT_ACTION;
  ev.pid     = (uint8_t)pid;
  ev.actType = actType;
  ev.actOut  = AO_BLOCKED;
  ev.actTgt  = (uint8_t)pid;
  if (survLen) *survLen = 0;

  // TREAT on a teammate: they have to be standing where you are (samehex():
  // same board, same cell), up, and free -- not mid-scene, where every other
  // action already refuses to touch them.
  int patient = pid;
  if (actType == ACT_TREAT && treatTo >= 0 && treatTo != pid) {
    if (treatTo >= MAX_PLAYERS || !samehex(pid, treatTo) ||
        G.players[treatTo].ll == 0 || encounters[treatTo].active) {
      ev.actWhy = ABW_NO_TARGET;
      actType   = 0xFF;   // falls to the switch's no-op below, still blocked
    } else {
      patient = treatTo;
    }
  }

  switch (actType) {
    case 0xFF:                                                       break;
    case ACT_FORAGE:  doForage (pid, terr, ev);                      break;
    case ACT_WATER:   doWater  (pid, terr, apParam, ev);             break;
    case ACT_TREAT:   doTreat  (pid, patient, terr, ev);             break;
    case ACT_SCAV:    doScav   (pid, terr, ev);                      break;
    case ACT_SHELTER: doShelter(pid, ev, settleOut);                 break;
    case ACT_CRAFT:   doCraft  (pid, terr, recipeId, ev, blockWhy);  break;
    case ACT_SURVEY:  doSurvey (pid, ev, survBuf, survCap, survLen); break;
    case ACT_REST:    doRest   (pid, ev);                            break;
    default:          ev.actWhy = ABW_BAD_ACT;                       break;
  }
  if (ev.actOut == AO_BLOCKED) {
    if (actType == ACT_CRAFT && ev.actWhy == ABW_NONE) ev.actWhy = ABW_CRAFT;
    *refuse = abwName(ev.actWhy);
  }

  ev.actNewLL  = p.ll;
  ev.actNewAP  = p.apLeft;
  enqEvt(ev);
  return ev.actOut == AO_SUCCESS;
}
