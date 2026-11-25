#pragma once
// ── Sync and broadcast: outbound state serialization ─────────────────────────
// Included from Esp32HexMapCrawl.ino after network-persistence.hpp.
// Has access to all globals, constants, structs, and functions defined above it.

// ── Lobby: pending clients waiting to pick an archetype ──────────────────────
// Each slot holds a WS client ID (0 = empty). Guarded by evtMux spinlock.
static uint32_t lobbyIds[MAX_PLAYERS] = {0};

// ── broadcastState() telemetry, surfaced via /state (game-server.hpp) ────────
static uint32_t g_broadcastSkips       = 0;  // total ticks skipped: G.mutex busy
static uint32_t g_broadcastSkipsConsec = 0;  // current consecutive-skip streak
static uint32_t g_broadcastPartial     = 0;  // ticks where >=1 client missed the send (backlogged)
static uint32_t g_broadcastNoRoom      = 0;  // ticks skipped: no heap block to copy the tick into

// Most `s` ticks a client's send queue may hold. The queue is 8 deep
// (WS_MAX_QUEUED_MESSAGES, build_opt.h) and the library DISCARDS whatever
// arrives once it is full -- so through a few seconds' Wi-Fi stall it used to
// fill with superseded 3-4 KB ticks and then drop every ack, nack, event and
// unicast behind them (2026-10-12: one 8 s stall lost 15 replies in a row; a
// lost kane_call meant a burst with no warning). A queued tick is stale 100 ms
// later anyway, so a backlogged client skips ticks instead, and the other six
// slots stay free for the messages that are not resent.
static constexpr size_t WS_STATE_MAX_QUEUED = 2;

// AsyncWebSocket's client-list lock: what textAll() holds while it walks the
// clients. broadcastState() walks them itself (to read each queue's depth), so
// it must hold it too -- a client is erased from that list, and destroyed, the
// moment it disconnects (async_tcp task, or cleanupClients() in loop()), so an
// AsyncWebSocketClient* used outside it can dangle. The member is private and
// the library offers no locked per-client walk. An explicit instantiation is
// exempt from access checking ([temp.explicit]), which is what lets this name
// it; a library that renames it fails to compile here instead of racing.
template <typename Tag, typename Tag::type M>
struct WsPrivate { friend typename Tag::type wsPrivate(Tag) { return M; } };
struct WsClientsLockTag {
  typedef asyncsrv::mutex_type AsyncWebSocket::*type;
  friend type wsPrivate(WsClientsLockTag);
};
template struct WsPrivate<WsClientsLockTag, &AsyncWebSocket::_ws_clients_lock>;
static asyncsrv::mutex_type& wsClientsLock() { return ws.*wsPrivate(WsClientsLockTag()); }

// ── Skill check broadcast ─────────────────────────────────────────────────────
static void broadcastCheck(int pid, uint8_t skill, CheckResult& r) {
  Log.notice("CHECK pid=%d skill=%d dn=%d r1=%d r2=%d sv=%d mod=%d tot=%d suc=%d",
             pid, (int)skill, (int)r.dn, (int)r.r1, (int)r.r2,
             (int)r.skillVal, (int)r.mods, (int)r.total, r.success ? 1 : 0);
  char buf[128]; int len;
  len = snprintf(buf, sizeof(buf),
    "{\"t\":\"ev\",\"k\":\"chk\",\"pid\":%d,\"sk\":%d,\"dn\":%d,"
    "\"r1\":%d,\"r2\":%d,\"sv\":%d,\"mod\":%d,\"tot\":%d,\"suc\":%d}",
    pid, (int)skill, r.dn,
    r.r1, r.r2, r.skillVal, r.mods, r.total, r.success ? 1 : 0);
  ws.textAll(buf, (size_t)len);
}

// ── Build lobby message for one client ───────────────────────────────────────
// ── Variant counts ───────────────────────────────────────────────────────────
// Emits the bare "N,N,..." body of the "vc" array, one entry per terrain.
// Built as a loop rather than a fixed %d list so widening NUM_TERRAIN (the
// bunker tunnel terrains took it 12 -> 16) can't silently truncate the array
// and leave the client's loadTerrainVariants() short.  Returns chars written.
static int appendVariantCounts(char* buf, size_t cap) {
  int pos = 0;
  for (int t = 0; t < NUM_TERRAIN && pos < (int)cap; t++)
    pos += snprintf(buf + pos, cap - pos, t ? ",%d" : "%d", terrainVariantCount[t]);
  return pos;
}

// {"t":"lobby","avail":[0,1,2,4,5]}  — indices of unconnected archetype slots
static void sendLobbyMsg(AsyncWebSocketClient* client) {
  LOG_VERBOSE("Lobby unicast id=%u", (unsigned)client->id());
  char buf[224]; int pos;   // was 72 — now also carries vc/sv/fa (NUM_TERRAIN entries), worst case ~130B
  pos = snprintf(buf, sizeof(buf), "{\"t\":\"lobby\",\"avail\":[");
  bool first = true;
  if (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
      if (!G.players[i].connected) {
        if (!first) buf[pos++] = ',';
        buf[pos++] = '0' + i;
        first = false;
      }
    }
    xSemaphoreGive(G.mutex);
  }
  // Variant counts are static for the boot session (set once by
  // setupVariantCounts() in setup()) — send them on first connect so the
  // client can start preloading hex/shelter/forage-animal art immediately,
  // instead of waiting for sync (which only arrives after picking a
  // character, by which point the boot loading screen has already closed).
  pos += snprintf(buf + pos, sizeof(buf) - pos, "],\"vc\":[");
  pos += appendVariantCounts(buf + pos, sizeof(buf) - pos);
  int len = snprintf(buf + pos, sizeof(buf) - pos,
    "],\"sv\":[%d,%d],\"fa\":%d}",
    shelterVariantCount[0], shelterVariantCount[1],
    forrageAnimalCount) + pos;
  client->text(buf, len);
}

// ── Broadcast updated lobby to all lobby clients ─────────────────────────────
// Called after a pick succeeds, so remaining lobby clients update their UI.
static void broadcastLobbyUpdate() {
  char buf[72]; int pos;
  pos = snprintf(buf, sizeof(buf), "{\"t\":\"lobby\",\"avail\":[");
  bool first = true;
  if (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
      if (!G.players[i].connected) {
        if (!first) buf[pos++] = ',';
        buf[pos++] = '0' + i;
        first = false;
      }
    }
    xSemaphoreGive(G.mutex);
  }
  int len = snprintf(buf + pos, sizeof(buf) - pos, "]}") + pos;

  // Snapshot IDs outside the spinlock, then send
  uint32_t snapIds[MAX_PLAYERS] = {0};
  taskENTER_CRITICAL(&evtMux);
  memcpy(snapIds, lobbyIds, sizeof(snapIds));
  taskEXIT_CRITICAL(&evtMux);

  int recipients = 0;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    if (!snapIds[i]) continue;
    AsyncWebSocketClient* cl = ws.client(snapIds[i]);
    if (cl) { cl->text(buf, len); recipients++; }
  }
  LOG_VERBOSE("Lobby broadcast to %d clients", recipients);
}

// Sparse burning-hex list shared by broadcastState()/sendSync() below: writes
// "[q,r,intensity],[q,r,intensity],..." (no brackets/key — caller wraps it in
// "fire":[ ... ]). Returns bytes written, same convention as snprintf. At the
// FIRE_CAP of 20 this is at most ~220 bytes. Must precede both callers below —
// C++ needs the declaration before first use, unlike the forward-declare
// trick hex-map.hpp uses for fireVisionPenalty() (this file has no reverse
// dependency forcing that).
static int appendFireArray(char* buf, size_t cap) {
  int  pos = 0;
  bool first = true;
  for (int r = 0; r < MAP_ROWS; r++) {
    for (int q = 0; q < MAP_COLS; q++) {
      if (W_hex[r][q].fire == 0) continue;
      if (!first) buf[pos++] = ',';
      pos += snprintf(buf + pos, cap - pos, "[%d,%d,%d]", q, r, (int)W_hex[r][q].fire);
      first = false;
    }
  }
  return pos;
}

// The caravan's consumable shelf as [[itemId, qty, pricePerUnit], ...] —
// empty slots are skipped so the client only ever sees what it can buy.
// The price rides along (items.cfg "value" via caravanPrice()) rather than
// being mirrored in game-data.js, so the server stays the only pricing
// authority. ≤ CARAVAN_STOCK_SLOTS × ~12 chars.
static int appendCaravanStock(char* buf, size_t cap) {
  int  pos = 0;
  bool first = true;
  for (int s = 0; s < CARAVAN_STOCK_SLOTS; s++) {
    uint8_t id = W.caravan.stockItem[s];
    if (!id || !W.caravan.stockQty[s]) continue;
    if (!first) buf[pos++] = ',';
    pos += snprintf(buf + pos, cap - pos, "[%d,%d,%d]",
                    (int)id, (int)W.caravan.stockQty[s], (int)caravanPrice(getItemDef(id)));
    first = false;
  }
  return pos;
}

// Sparse flooded-hex list, same shape/convention as appendFireArray() above
// (caller wraps it in "flood":[ ... ]). At FLOOD_CAP of 15 this is at most
// ~165 bytes.
static int appendFloodArray(char* buf, size_t cap) {
  int  pos = 0;
  bool first = true;
  for (int r = 0; r < MAP_ROWS; r++) {
    for (int q = 0; q < MAP_COLS; q++) {
      if (W_hex[r][q].flood == 0) continue;
      if (!first) buf[pos++] = ',';
      pos += snprintf(buf + pos, cap - pos, "[%d,%d,%d]", q, r, (int)W_hex[r][q].flood);
      first = false;
    }
  }
  return pos;
}

// ── Tunnel sync (unicast) ───────────────────────────────────────────────────
// The whole fogged bunker tunnel board in one message. Sent when a player
// descends, and again from sendSync() when someone reconnects while already
// underground -- without that second case they would come back to an empty
// board with no way to redraw it.
//
// 16x10 at 6 chars/cell is 960 chars, so this fits a small stack buffer; it
// deliberately does NOT reuse sendSync()'s 40 KB PSRAM buffer.
static void sendTunnelSync(AsyncWebSocketClient* client) {
  // header ~70 + map 960 + op 320 + lt 320 + closers: ~1.7 KB at 16x10
  char buf[1800];
  int pid = findSlot(client->id());
  if (pid < 0) return;
  int visR; bool maskRes;
  int pq, pr;
  if (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
    Log.warning("sendTunnelSync: G.mutex timeout");
    return;
  }
  playerVisParams(pid, &visR, &maskRes);
  noteVisSent(pid, visR);
  pq = G.players[pid].tq; pr = G.players[pid].tr;
  int pos = snprintf(buf, sizeof(buf),
    "{\"t\":\"tsync\",\"cols\":%d,\"rows\":%d,\"vr\":%d,\"q\":%d,\"r\":%d,\"map\":\"",
    (int)TUN_COLS, (int)TUN_ROWS, visR, pq, pr);
  pos += encodeTunnelFog(buf + pos, (int)sizeof(buf) - pos, pq, pr, visR, maskRes, pid);
  // Which sides of each cell are open (tunnels.hpp), for the same cells.
  pos += snprintf(buf + pos, sizeof(buf) - pos, "\",\"op\":\"");
  pos += encodeTunnelOps(buf + pos, (int)sizeof(buf) - pos, pq, pr, visR, pid);
  // Which cells are lit, and in what order they came on (tunnels.hpp).
  pos += snprintf(buf + pos, sizeof(buf) - pos, "\",\"lt\":\"");
  pos += encodeTunnelLights(buf + pos, (int)sizeof(buf) - pos);
  xSemaphoreGive(G.mutex);
  pos += snprintf(buf + pos, sizeof(buf) - pos, "\"}");
  client->text(buf, (size_t)pos);
  Log.notice("tsync pid=%d %dx%d at (%d,%d) vr=%d bytes=%d",
             pid, (int)TUN_COLS, (int)TUN_ROWS, pq, pr, visR, pos);
}

// ── Sync pacing ───────────────────────────────────────────────────────────────
// A sync is one ~32 KB message (and the eco state after it), and
// AsyncWebSocketClient::text() copies it into a std::vector: with no block that
// big left anywhere, operator new throws and the board aborts. On 2026-10-23
// five picks at once (bots/sync_burst.py) did exactly that on the fifth --
// "abort() ... makeSharedBuffer ... sendSync ... handleMsg_pick", reset reason
// PANIC -- after the first four had taken the internal heap from 118 KB to
// 56 KB and taken 5-8 s each to arrive. Picks come in bursts for real: four
// survivors dying at one dawn re-pick together, phones rejoin together after a
// Wi-Fi blip, a regen resyncs everyone.
//
// So a pick only queues its sync, and GameLoop sends them one at a time
// (serviceSyncQueue(), every tick): the next goes once the last one has left
// its socket's queue (or SYNC_GAP_MAX_MS has passed), and only while the heap
// still has a block big enough to copy it into. sendSync() checks again just
// before the copy and puts the sync back in the queue rather than crash.
static constexpr uint32_t SYNC_GAP_MAX_MS = 1500;
static constexpr size_t   SYNC_ROOM       = 48 * 1024;   // a sync is ~32-34 KB; the eco state follows it
struct PendingSync { uint32_t wsId; int8_t pid; uint32_t sinceMs; };
static PendingSync  g_syncQ[MAX_PLAYERS + 2];
static int          g_syncQN       = 0;
static portMUX_TYPE g_syncMux      = portMUX_INITIALIZER_UNLOCKED;
static uint32_t     g_syncLastWsId = 0, g_syncLastMs = 0;
static uint32_t     g_syncWaits    = 0;   // syncs that waited for room or a turn (/state mem.syncWaits)

// Any task. One entry per socket; a socket that asks again keeps its place.
static void queueSync(uint32_t wsId, int pid) {
  bool queued = false;
  portENTER_CRITICAL(&g_syncMux);
  int i = 0;
  while (i < g_syncQN && g_syncQ[i].wsId != wsId) i++;
  if (i < (int)(sizeof(g_syncQ) / sizeof(g_syncQ[0]))) {
    if (i == g_syncQN) { g_syncQ[i].sinceMs = millis(); g_syncQN++; }
    g_syncQ[i].wsId = wsId;
    g_syncQ[i].pid  = (int8_t)pid;
    queued = true;
  }
  portEXIT_CRITICAL(&g_syncMux);
  forgetVisSent(pid);   // serviceVisRefresh() waits for this sync's "vr"
  if (!queued) Log.error("queueSync: queue full, pid=%d wsId=%u gets no sync", pid, (unsigned)wsId);
}

static bool syncRoom(size_t bytes) {
  return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >= bytes;
}

static void sendSync(uint32_t wsId, int pid);

// GameLoop, every tick, without G.mutex (sendSync takes it). Clients are only
// touched under wsClientsLock(), looked up by id: GameLoop is not the task
// that destroys them, so a pointer kept across a disconnect would dangle.
static void serviceSyncQueue() {
  if (!g_syncQN) return;
  uint32_t now = millis();
  if (g_syncLastMs && now - g_syncLastMs < SYNC_GAP_MAX_MS) {
    bool busy = false;
    {
      asyncsrv::lock_guard_type lk(wsClientsLock());
      for (AsyncWebSocketClient& c : ws.getClients())
        if (c.id() == g_syncLastWsId) { busy = c.queueLen() > WS_STATE_MAX_QUEUED; break; }
    }
    if (busy) return;   // the last sync is still going out
  }
  if (!syncRoom(SYNC_ROOM)) {
    static uint32_t lastWarnMs = 0;
    if (now - lastWarnMs >= 2000) {
      lastWarnMs = now;
      Log.warning("SYNC waiting: largest free block %u B < %u, %d queued",
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)SYNC_ROOM, g_syncQN);
    }
    return;
  }
  PendingSync ps;
  portENTER_CRITICAL(&g_syncMux);
  ps = g_syncQ[0];
  g_syncQN--;
  for (int i = 0; i < g_syncQN; i++) g_syncQ[i] = g_syncQ[i + 1];
  portEXIT_CRITICAL(&g_syncMux);
  if (findSlot(ps.wsId) != ps.pid) return;   // gone, or no longer holds that seat
  if (now - ps.sinceMs > TICK_MS) g_syncWaits++;
  g_syncLastWsId = ps.wsId;
  g_syncLastMs   = now;
  sendSync(ps.wsId, ps.pid);
}

// ── Sync message (unicast to one client on connect) ──────────────────────────
// Buffer: map=4275×6=25650 + header~55 + players~1200 + ground items + margin,
// + up to SYNC_TRAIL_CAP of trail records. Only serviceSyncQueue() calls this
// (GameLoop); everyone else queues (queueSync()).
static constexpr int SYNC_TRAIL_CAP = 3500;   // 500 records: a crowded disk's worth
static void sendSync(uint32_t wsId, int pid) {
  PSRAM_STATIC(char, buf, [44000]);  // 75×57 map fog encoding (6 chars/cell); PSRAM — was 40 KB of internal .bss
  // One-shot (join/regen), never on the hot 100ms tick path, so a few retries
  // here is cheap insurance; a miss goes back in the queue for the next tick
  // (it used to send the client an error and nothing else).
  bool gotMutex = false;
  for (int attempt = 0; attempt < 3 && !gotMutex; attempt++) {
    gotMutex = (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(20)) == pdTRUE);
  }
  if (!gotMutex) {
    Log.warning("sendSync pid=%d: G.mutex timeout after 3 attempts, requeued", pid);
    queueSync(wsId, pid);
    return;
  }

  Player& me = G.players[pid];
  int visR; bool maskRes;
  playerVisParams(pid, &visR, &maskRes);
  noteVisSent(pid, visR);

  int pos = snprintf(buf, sizeof(buf),
    "{\"t\":\"sync\",\"id\":%d,\"pv\":%d,\"tk\":%lu,\"vr\":%d,\"map\":\"",
    pid, PROTO_VERSION, (unsigned long)G.tickId, visR);
  int mapStart = pos;
  pos += encodeMapFog(buf + pos, (int)sizeof(buf) - pos, me.q, me.r, visR, maskRes, pid);
  int mapLen = pos - mapStart;
  // Which way everyone in sight went (trails.hpp), for the cells just sent.
  pos += snprintf(buf + pos, sizeof(buf) - pos, "\",\"trl\":\"");
  pos += encodeTrailDisk(buf + pos, min(SYNC_TRAIL_CAP, (int)sizeof(buf) - pos), me.q, me.r, visR);
  pos += snprintf(buf + pos, sizeof(buf) - pos, "\",\"p\":[");

  for (int i = 0; i < MAX_PLAYERS; i++) {
    Player& p = G.players[i];
    if (i) buf[pos++] = ',';
    // Basic / legacy fields
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      "{\"id\":%d,\"on\":%d,\"q\":%d,\"r\":%d,\"sc\":%d,\"nm\":\"%s\","
      "\"inv\":[%d,%d,%d,%d,%d],\"sp\":%d,",
      i, p.connected ? 1 : 0, p.q, p.r, p.score, p.name,
      p.inv[0], p.inv[1], p.inv[2], p.inv[3], p.inv[4],
      p.steps);
    // Survivor vitals.  "is" and "llCap" are NOT here: appendPackArrays()
    // emits both, and they are the EFFECTIVE values (base + equipment), which
    // is what the client sizes its pack grid and LIFE LEVEL track from.
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      "\"ll\":%d,\"food\":%d,\"water\":%d,\"rad\":%d,"
      "\"arch\":%d,\"fth\":%d,\"wth\":%d,\"ap\":%d,\"wnd\":[%d,%d],\"rt\":%d,",
      p.ll, p.food, p.water, p.radiation,
      p.archetype,
      (int)p.fThreshBelow, (int)p.wThreshBelow, (int)p.apLeft,
      (int)p.wounds[WOUND_MINOR], (int)p.wounds[WOUND_MAJOR], p.resting ? 1 : 0);
    // Skills array
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      "\"sk\":[%d,%d,%d,%d,%d],",
      p.skills[0], p.skills[1], p.skills[2], p.skills[3], p.skills[4]);
    // Inventory grid + equipment slots + effective pack size / LL ceiling
    pos = appendPackArrays(buf, sizeof(buf), pos, i);
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      ",\"kr\":%lu,\"enc\":%d,\"dp\":%d,\"tq\":%d,\"tr\":%d}",
      (unsigned long)p.knownRecipes,
      encounters[i].active ? 1 : 0,
      (int)p.depth, (int)p.tq, (int)p.tr);
  }
  // Everything lying on the ground: piles ("gi") and remains ("rm")
  pos += snprintf(buf + pos, sizeof(buf) - pos, "],");
  pos = appendGroundArrays(buf, sizeof(buf), pos);
  // Shared game-state object + variant counts
  // wt: the board's clock, ms -- the wind (wind.hpp) is a function of it, so
  // the clients draw the wind the fire and the Doom's nose are using.
  pos += snprintf(buf + pos, sizeof(buf) - pos,
    ",\"gs\":{\"tc\":%d,\"dc\":%d,\"wp\":%d,\"wt\":%lu},"
    "\"world\":{\"caravan\":{\"q\":%d,\"r\":%d,\"active\":%d,\"inv\":[%d,%d,%d,%d,%d],\"stock\":[",
    G.threatClock, G.dayCount, (int)G.weatherPhase, (unsigned long)millis(),
    (int)W.caravan.q, (int)W.caravan.r, W.caravan.active ? 1 : 0,
    W.caravan.inv[0], W.caravan.inv[1], W.caravan.inv[2], W.caravan.inv[3], W.caravan.inv[4]);
  pos += appendCaravanStock(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos,
    "]},\"doom\":{\"q\":%d,\"r\":%d,\"awareness\":%d},",
    (int)W.creepingDoom.q, (int)W.creepingDoom.r, (int)W.creepingDoom.awareness);
  pos += appendKaneJson(buf + pos, sizeof(buf) - pos);   // Machine Gun Kane (kane.hpp)
  pos += appendVacJson(buf + pos, sizeof(buf) - pos);    // VACANCY (vacancy.hpp), its own comma
  pos += appendGhostJson(buf + pos, sizeof(buf) - pos);  // wasteland ghosts (ghosts.hpp), its own comma
  pos += appendLabJson(buf + pos, sizeof(buf) - pos);    // RUNAWAY SCIENCE (lab.hpp), its own comma
  pos += appendNcJson(buf + pos, sizeof(buf) - pos);     // THE NULL CAMP (nullcamp.hpp), its own comma
  pos += appendDshJson(buf + pos, sizeof(buf) - pos, true);   // the Dshingus (dshingus.hpp): counts and spots, its own comma
  pos += appendBonneyJson(buf + pos, sizeof(buf) - pos);  // ONE-HAND BONNEY (bonney.hpp), its own comma
  pos += snprintf(buf + pos, sizeof(buf) - pos, ",\"fire\":[");
  pos += appendFireArray(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos, "],\"flood\":[");
  pos += appendFloodArray(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos, "]},\"vc\":[");
  pos += appendVariantCounts(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos,
    "],\"sv\":[%d,%d],\"fa\":%d}",
    shelterVariantCount[0], shelterVariantCount[1],
    forrageAnimalCount);
  uint32_t tickLog = G.tickId;
  bool below = me.depth;
  // buf is one static copy, but only GameLoop builds syncs now, so it can be
  // let go before the copy. (When picks sent their own on async_tcp, the copy
  // had to happen under G.mutex or the regen resync on GameLoop could
  // overwrite buf mid-copy.)
  xSemaphoreGive(G.mutex);

  // text() copies into a vector of `pos` bytes and aborts the board if that
  // cannot be had (see "Sync pacing"): with no such block now, the sync goes
  // back in the queue for a later tick instead.
  if (!syncRoom((size_t)pos + 4096)) {
    Log.warning("SYNC pid=%d deferred: no %d B block to copy it into", pid, pos);
    queueSync(wsId, pid);
    return;
  }
  bool sent = false;
  {
    asyncsrv::lock_guard_type lk(wsClientsLock());
    for (AsyncWebSocketClient& c : ws.getClients()) {
      if (c.id() != wsId) continue;
      if (c.status() == WS_CONNECTED) {
        c.text(buf, (size_t)pos);
        // Reconnecting while underground: the sync above only carries the
        // surface map, so hand over the tunnel board too or this player comes
        // back to an empty screen with no way to redraw it. Sent after the
        // sync so the client has its player id (and therefore its own depth)
        // first.
        if (below) sendTunnelSync(&c);
        // The Understory's latest published state (scars, then veins/bodies/
        // daisies), read through its swapped index -- never races the Eco task.
        ecoSendPublished(&c);
        sent = true;
      }
      break;
    }
  }
  if (sent)
    Log.notice("SYNC pid=%d tick=%lu mapBytes=%d totalBytes=%d",
               pid, (unsigned long)tickLog, mapLen, pos);
  else
    Log.notice("SYNC pid=%d dropped: socket %u gone before it went out", pid, (unsigned)wsId);
}

// ── Periodic state broadcast (all clients) ───────────────────────────────────
// Buffer: MAX_SEATED (5) players × ~385 chars + header/footer ~80 = ~2000; sized at 4096
// to safely accommodate it[INV_SLOTS_MAX]+iq[INV_SLOTS_MAX]+eq[5]+is+llCap
// per player (~195 chars × 6 = 1170) — see appendPackArrays()
// plus the "world" block (caravan incl. its ≤4-entry shelf, doom, sparse
// fire + flood lists — ~250 bytes at the FIRE_CAP of 20; sized up front when
// caravan alone landed).
static void broadcastState() {
  // 3328 covered it[12]+iq[12]; INV_SLOTS_MAX is 18 now and appendPackArrays()
  // also emits "is"/"llCap", which is ~70 B more per player (~420 for six).
  PSRAM_STATIC(char, buf, [4096]);
  // Runs unconditionally every 100ms tick, so keep the retry tight: 2× 8ms
  // (16ms worst case) instead of one 5ms try — enough to ride out the brief
  // holders elsewhere (drainEvents ~5ms, trade-expiry sweep ~2ms/offer)
  // without risking a meaningfully late tick.
  bool gotMutex = false;
  for (int attempt = 0; attempt < 2 && !gotMutex; attempt++) {
    gotMutex = (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(8)) == pdTRUE);
  }
  if (!gotMutex) {
    g_broadcastSkips++;
    g_broadcastSkipsConsec++;
    static uint32_t lastBusyLogMs = 0;
    uint32_t nowMs = millis();
    if (nowMs - lastBusyLogMs >= 1000) {
      lastBusyLogMs = nowMs;
      LOG_VERBOSE("broadcastState: G.mutex busy (rate-limited) totalSkips=%lu consec=%lu",
                  (unsigned long)g_broadcastSkips, (unsigned long)g_broadcastSkipsConsec);
    }
    return;
  }
  g_broadcastSkipsConsec = 0;

  int pos = snprintf(buf, sizeof(buf),
    "{\"t\":\"s\",\"tk\":%lu,\"p\":[", (unsigned long)G.tickId);
  // Seated survivors only, each tagged with its seat. An empty seat's block
  // was ~300 B of stale numbers that no client draws (everything gates on
  // "on"), sent 10x a second to every socket. A seat missing from the list
  // is offline -- clients mark it so (network.js _msgState, bots/state.py).
  bool firstP = true;
  for (int i = 0; i < MAX_PLAYERS; i++) {
    Player& p = G.players[i];
    if (!p.connected) continue;
    if (!firstP) buf[pos++] = ',';
    firstP = false;
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      "{\"id\":%d,\"q\":%d,\"r\":%d,\"sc\":%d,\"inv\":[%d,%d,%d,%d,%d],\"on\":%d,\"sp\":%d,"
      "\"ll\":%d,\"food\":%d,\"water\":%d,\"rad\":%d,"
      "\"ap\":%d,\"fth\":%d,\"wth\":%d,\"wnd\":[%d,%d],\"vm\":%d,\"rt\":%d,\"uf\":%d,",
      i, p.q, p.r, p.score,
      p.inv[0], p.inv[1], p.inv[2], p.inv[3], p.inv[4],
      p.connected ? 1 : 0, p.steps,
      p.ll, p.food, p.water, p.radiation,
      (int)p.apLeft, (int)p.fThreshBelow, (int)p.wThreshBelow,
      (int)p.wounds[WOUND_MINOR], (int)p.wounds[WOUND_MAJOR], (int)computeValidMoves(i),
      // Resting used to ride only in sync, so "resting" and "simply out of
      // AP" looked the same from the tick -- and one survivor who never
      // actually rested holds the whole fleet's day open.
      p.resting ? 1 : 0,
      // Equipped daily-cost items not paid for today (unfuelledMask()): a
      // stalled bike, which every client fades off the map. ~7 B a player.
      (int)unfuelledMask(i));
    pos = appendPackArrays(buf, sizeof(buf), pos, i);
    pos += snprintf(buf + pos, sizeof(buf) - pos,
      ",\"enc\":%d,\"dp\":%d,\"tq\":%d,\"tr\":%d}",
      encounters[i].active ? 1 : 0,
      // Bunker tunnels: which board this survivor is on, and where on it.
      // q/r above stay pinned to their entrance hatch while dp is 1, which
      // is what lets the surface keep drawing them at the hatch they went
      // down. ~14 B per player worst case.
      (int)p.depth, (int)p.tq, (int)p.tr);
  }
  pos += snprintf(buf + pos, sizeof(buf) - pos,
    "],\"gs\":{\"tc\":%d,\"dc\":%d,\"wp\":%d,\"wt\":%lu},"
    "\"world\":{\"caravan\":{\"q\":%d,\"r\":%d,\"active\":%d,\"inv\":[%d,%d,%d,%d,%d],\"stock\":[",
    G.threatClock, G.dayCount, (int)G.weatherPhase, (unsigned long)millis(),
    (int)W.caravan.q, (int)W.caravan.r, W.caravan.active ? 1 : 0,
    W.caravan.inv[0], W.caravan.inv[1], W.caravan.inv[2], W.caravan.inv[3], W.caravan.inv[4]);
  pos += appendCaravanStock(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos,
    "]},\"doom\":{\"q\":%d,\"r\":%d,\"awareness\":%d},",
    (int)W.creepingDoom.q, (int)W.creepingDoom.r, (int)W.creepingDoom.awareness);
  pos += appendKaneJson(buf + pos, sizeof(buf) - pos);   // Machine Gun Kane (kane.hpp)
  pos += appendVacJson(buf + pos, sizeof(buf) - pos);    // VACANCY (vacancy.hpp), its own comma
  pos += appendGhostJson(buf + pos, sizeof(buf) - pos);  // wasteland ghosts (ghosts.hpp), its own comma
  pos += appendLabJson(buf + pos, sizeof(buf) - pos);    // RUNAWAY SCIENCE (lab.hpp), its own comma
  pos += appendNcJson(buf + pos, sizeof(buf) - pos);     // THE NULL CAMP (nullcamp.hpp), its own comma
  pos += appendDshJson(buf + pos, sizeof(buf) - pos, false);  // the Dshingus counts; spots come in sync and ev dsh
  pos += appendBonneyJson(buf + pos, sizeof(buf) - pos);  // ONE-HAND BONNEY (bonney.hpp), its own comma
  pos += snprintf(buf + pos, sizeof(buf) - pos, ",\"fire\":[");
  pos += appendFireArray(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos, "],\"flood\":[");
  pos += appendFloodArray(buf + pos, sizeof(buf) - pos);
  pos += snprintf(buf + pos, sizeof(buf) - pos, "]}}");
  xSemaphoreGive(G.mutex);

  // The shared copy is a std::vector, and like every text() copy it aborts the
  // board when no block that big is left (see "Sync pacing"). Skip the tick
  // instead: the next one supersedes it 100 ms later.
  if (!syncRoom((size_t)pos + 1024)) {
    g_broadcastNoRoom++;
    return;
  }
  // textAll(), plus one test: a client already holding WS_STATE_MAX_QUEUED
  // messages is passed over this tick. Same recipients, same single shared
  // copy, same lock held across the walk (wsClientsLock() above), taken after
  // G.mutex is released exactly as textAll() always was.
  AsyncWebSocketSharedBuffer shared = std::make_shared<std::vector<uint8_t>>(
      (const uint8_t*)buf, (const uint8_t*)buf + pos);
  int held = 0, dropped = 0;
  {
    asyncsrv::lock_guard_type lk(wsClientsLock());
    for (AsyncWebSocketClient& c : ws.getClients()) {
      if (c.status() != WS_CONNECTED) continue;
      if (c.queueLen() >= WS_STATE_MAX_QUEUED) { held++; continue; }
      if (!c.text(shared)) dropped++;
    }
  }
  // setCloseClientOnQueueFull(false) (see handleConnect): a backlogged client
  // misses ticks rather than being closed. Count the ticks where anyone did,
  // so a chronically lagging client is visible in /state.
  if (held || dropped) {
    g_broadcastPartial++;
    static uint32_t lastPartialLogMs = 0;
    uint32_t nowMs = millis();
    if (nowMs - lastPartialLogMs >= 1000) {
      lastPartialLogMs = nowMs;
      LOG_VERBOSE("broadcastState: held=%d dropped=%d (rate-limited) totalPartial=%lu",
                  held, dropped, (unsigned long)g_broadcastPartial);
    }
  }
}
