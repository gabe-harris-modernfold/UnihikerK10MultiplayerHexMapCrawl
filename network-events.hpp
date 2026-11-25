#pragma once
// ── Event queue drain: Core-1 async broadcast interface ──────────────────────
// Included from Esp32HexMapCrawl.ino after network-persistence.hpp.
// Has access to all globals, constants, structs, and functions defined above it.
// NOTE: enqEvt() and the event queue globals (pendingEvents[], pendingCount,
//       evtMux) remain in Esp32HexMapCrawl.ino — all game_logic files depend on
//       them and are included before this file.

// ── Chronicle phrasing for the eight action types ────────────────────────────
// Index matches ev.actType (5 is unused). Each returns a predicate — the
// screen supplies the name in front of it. Keep these under ~46 chars so they
// fit K10LogEntry::text.
static const char* actProse(uint8_t type, bool ok) {
  switch (type) {
    case 0: return ok ? K10_SAY("coaxes a meal out of dead ground.",
                                "finds what the birds missed.",
                                "brings back roots, and they are enough.")
                      : K10_SAY("turns over stones and finds only stones.",
                                "comes back with dirt and nothing else.",
                                "goes hungry for the trying.");
    case 1: return ok ? K10_SAY("draws water clean enough to keep.",
                                "finds a seep still running.",
                                "fills the cans and does not hurry back.")
                      : K10_SAY("tastes the water and spits it out.",
                                "finds the well dry to the stone.",
                                "comes back with the cans light.");
    case 2: return ok ? K10_SAY("binds the wound and it holds.",
                                "stitches what can be stitched.",
                                "cleans the rot out before it spreads.")
                      : K10_SAY("does what can be done. It is not much.",
                                "runs out of clean cloth.",
                                "cannot stop the bleeding for long.");
    case 3: return ok ? K10_SAY("pries something useful from the wreck.",
                                "strips the ruin down to its good bones.",
                                "finds a cache nobody else did.")
                      : K10_SAY("finds the ruin picked clean already.",
                                "cuts a hand on rusted nothing.",
                                "comes out of the wreck empty.");
    case 4: return ok ? K10_SAY("raises a roof against the night.",
                                "makes a place out of the wind.",
                                "builds it low and builds it to last.")
                      : K10_SAY("loses the frame to the wind.",
                                "builds it twice and it falls twice.",
                                "gives up on the shelter before dark.");
    case 5: return ok ? K10_SAY("puts something together that mostly works.",
                                "follows the scrawled notes and it holds.",
                                "assembles it exactly the way the notes said.")
                      : K10_SAY("can't make the pieces fit today.",
                                "is missing something the recipe needs.",
                                "gives up on the recipe for now.");
    case 6: return ok ? K10_SAY("reads the land and marks the map.",
                                "takes the high ground and looks long.",
                                "puts a name to what was blank.")
                      : K10_SAY("climbs high and sees only haze.",
                                "loses the horizon to dust.",
                                "maps nothing worth keeping.");
    case 7: return     K10_SAY("sleeps, badly, and wakes anyway.",
                               "rests. The dark passes over.",
                               "lies down and lets the day go.");
    default: return ok ? "does the work and it comes good."
                       : "does the work and it comes to nothing.";
  }
}

// ── Event sequence stamp ──────────────────────────────────────────────────────
// Every message built from a queued GameEvent carries that event's seq as "sq"
// (stamped in enqEvt()), so a client can dedupe exactly across sockets and
// check ordering. It is spliced in after the opening brace here
// rather than added to thirty-odd format strings. Messages that never went
// through the queue (chk, nm, quake, settle, the eraseslot left) carry none.
// Only drainEvents() calls these, on the GameLoop task, so one buffer is safe.
static uint32_t s_drainSeq = 0;

static int evStamp(const char* json, int len, char* out, int cap) {
  if (len <= 1 || json[0] != '{') return -1;
  int n = snprintf(out, (size_t)cap, "{\"sq\":%lu,", (unsigned long)s_drainSeq);
  if (n <= 0 || n + len > cap) return -1;
  memcpy(out + n, json + 1, (size_t)(len - 1));   // everything after the '{'
  out[n + len - 1] = 0;
  return n + len - 1;
}

static char s_evStampBuf[320];   // 288-byte event buf + the "sq" prefix

static void evTextAll(const char* json, int len) {
  int n = evStamp(json, len, s_evStampBuf, sizeof(s_evStampBuf));
  if (n > 0) ws.textAll(s_evStampBuf, (size_t)n);
  else       ws.textAll(json, (size_t)len);
}

static void evTextTo(AsyncWebSocketClient* cl, const char* json, int len) {
  int n = evStamp(json, len, s_evStampBuf, sizeof(s_evStampBuf));
  if (n > 0) cl->text(s_evStampBuf, (size_t)n);
  else       cl->text(json, (size_t)len);
}

// A death whose seat EVT_DOWNED could not release (G.mutex busy): the socket
// it moved to the lobby, by slot. refreshWsLiveness() finishes the release.
// GameLoop only, like both of them.
static uint32_t downedSeatPending[MAX_PLAYERS] = {0};

// Sleeping rough (EVT_DAWN's dawnRough): one line in the book and the cut
// scene that laughs at it (FXK_ROUGH, ui-scenes.hpp section 12b). Once a day,
// however many slept out -- most nights that is nearly everybody, and the
// book is not a roll call. Up a tree in the Rust Forest it is the branch; on
// open ground it is the vulture and the chalk outline, turn about. The cue's
// arg carries the variant (low bits), the sleeper's archetype (<< 4) and
// their seat (<< 8): what the LCD cannot look up for itself, and the seat for
// the TV, whose ring names a survivor but not where they sit.
//
// The line goes in the book now; the cue waits ROUGH_CUE_MS. It is raised in
// the same drain as the dawn's chapter card, and the compositor takes every
// waiting cue at once and plays only the most urgent: side by side with DAWN
// it would simply be dropped. Late, it finds the card already up and waits
// its turn behind it, on the LCD and on the TV's ring alike.
static constexpr uint32_t ROUGH_CUE_MS = 1500;
static uint16_t s_roughDay  = 0;
static uint8_t  s_roughTurn = 0;
static struct { bool on; int8_t pid; uint16_t arg; uint32_t at; char line[56]; } s_roughCue = {};
static void roughSay(int8_t pid, uint8_t where, uint16_t day) {
  if (day == s_roughDay) return;           // one dawn split across two drains
  s_roughDay = day;
  const uint8_t v = (where == 2) ? 1 : ((s_roughTurn++ & 1) ? 2 : 0);
  const char* line;
  if (v == 0)      line = K10_SAY("slept on the bare ground. The vultures took notes.",
                                  "spent the night in the dirt. The dirt won.",
                                  "slept rough and woke up being measured by a vulture.");
  else if (v == 1) line = K10_SAY("slept in a tree. Briefly.",
                                  "tried sleeping up a tree. The tree said no.",
                                  "slept in a tree and came down the fast way.");
  else             line = K10_SAY("slept so rough that somebody drew the chalk outline.",
                                  "slept out in the open and woke to their own funeral.",
                                  "slept on the ground. The locals held a small service.");
  static const uint8_t GLY[3] = { GLY_ROUGH, GLY_ROUGH_TREE, GLY_ROUGH_CHALK };
  k10LogAdd(line, pid, TONE_ILL, GLY[v]);
  // A byte read without the mutex: it is set once, when the survivor is made.
  const uint8_t arch = G.players[pid].archetype < 6 ? G.players[pid].archetype : 0;
  s_roughCue.on  = true;
  s_roughCue.pid = pid;
  s_roughCue.arg = (uint16_t)(v | (arch << 4) | ((pid & 15) << 8));
  s_roughCue.at  = millis() + ROUGH_CUE_MS;
  strncpy(s_roughCue.line, line, sizeof(s_roughCue.line) - 1);
  s_roughCue.line[sizeof(s_roughCue.line) - 1] = 0;
}
// Every drain: the held cue, once its time has come.
static void roughCueDue() {
  if (!s_roughCue.on || (int32_t)(millis() - s_roughCue.at) < 0) return;
  s_roughCue.on = false;
  fxCue(FXK_ROUGH, s_roughCue.pid, s_roughCue.line, nullptr, s_roughCue.arg);
}

// ── Drain event queue ─────────────────────────────────────────────────────────
static void drainEvents() {
  // Static, so a G.mutex timeout below really does fall back to the last
  // snapshot, as its log line says. As stack locals they were uninitialised
  // on that path, and col_fail and the vision-culled events were routed by
  // whatever garbage was there. Only the GameLoop task calls this.
  static int16_t  pq[MAX_PLAYERS], pr[MAX_PLAYERS];
  static bool     conn[MAX_PLAYERS];
  static uint32_t wsId[MAX_PLAYERS];
  static int      visR[MAX_PLAYERS];
  // Below ground pq/pr are the hatch and visR is the tunnel radius, so the
  // surface events culled by sight (fire_spread, flood_washout) skip them.
  static uint8_t  pdep[MAX_PLAYERS];
  // Condition, for the chronicle's plates: enc_res reports what a hazard cost
  // but not what it left behind, and the plate wants the figure after.
  static uint8_t  pll[MAX_PLAYERS], prad[MAX_PLAYERS];

  if (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
    for (int i = 0; i < MAX_PLAYERS; i++) {
      conn[i] = G.players[i].connected;
      pq[i]   = G.players[i].q;
      pr[i]   = G.players[i].r;
      wsId[i] = G.players[i].wsClientId;
      pdep[i] = G.players[i].depth;
      pll[i]  = G.players[i].ll;
      prad[i] = G.players[i].radiation;
      if (conn[i]) {
        bool mr;
        playerVisParams(i, &visR[i], &mr);
      } else {
        visR[i] = 0;
      }
    }
    xSemaphoreGive(G.mutex);
  } else {
    Log.warning("drainEvents: G.mutex timeout - using stale player snapshot");
  }

  // Atomically snapshot the event queue so Core-0 connect/disconnect handlers
  // can enqueue safely while we drain on Core-1 without a race on pendingCount.
  // PSRAM, not the stack: at ~6 KB this was most of the GameLoop task's stack
  // (see its size in setup()). Only gameLoopTask calls drainEvents(), so one
  // static copy is safe.
  PSRAM_STATIC(GameEvent, snapshot, [EVT_QUEUE_SIZE]);
  int snapCount = 0;
  taskENTER_CRITICAL(&evtMux);
  snapCount = pendingCount;
  if (snapCount > 0) memcpy(snapshot, pendingEvents, snapCount * sizeof(GameEvent));
  pendingCount = 0;
  taskEXIT_CRITICAL(&evtMux);

  if (snapCount > 0) LOG_VERBOSE("drainEvents: %d pending", snapCount);

  // Longest payload is enc_res at ~216 chars worst case; 288 leaves headroom.
  char buf[288];
  bool saveAfterDrain = false;   // a fall left piles on the ground -- persist them
  // Who slept rough this dawn: a reservoir of one, so whoever gets laughed at
  // is a fair pick among them, and roughSay() hears it once the loop is done.
  int8_t   roughWho = -1;
  uint8_t  roughWhere = 0, roughN = 0;
  uint16_t roughDay = 0;
  for (int i = 0; i < snapCount; i++) {
    GameEvent& ev = snapshot[i];
    int len = 0;
    s_drainSeq = ev.seq;   // stamped onto every message this event produces
    encStatsNote(ev);   // K10 Encounters screen tallies (ui-screens.hpp)
    switch (ev.type) {

      case EVT_COLLECT:
        Log.notice("EVT col pid=%d q=%d r=%d res=%d amt=%d rem=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res, (int)ev.amt, (int)ev.dawnLL);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"col\",\"pid\":%d,\"q\":%d,\"r\":%d,\"res\":%d,\"amt\":%d,\"rem\":%d,\"dp\":%d}",
          ev.pid, ev.q, ev.r, ev.res, ev.amt, (int)ev.dawnLL, (int)ev.depth);
        evTextAll(buf, len);
        break;

      case EVT_COLLECT_FAIL:
        Log.notice("EVT col_fail pid=%d q=%d r=%d res=%d reason=%d cap=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res, (int)ev.amt, (int)ev.dawnLL);
        // Sent only to the player who attempted the pickup — others don't need to know.
        // `cap` (dawnLL) is the effective pack size; 0 for the desync reason.
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"col_fail\",\"pid\":%d,\"q\":%d,\"r\":%d,\"res\":%d,\"reason\":%d,\"cap\":%d,\"dp\":%d}",
          ev.pid, ev.q, ev.r, ev.res, ev.amt, (int)ev.dawnLL, (int)ev.depth);
        if (ev.pid < MAX_PLAYERS && conn[ev.pid]) {
          AsyncWebSocketClient* cl = ws.client(wsId[ev.pid]);
          if (cl) evTextTo(cl, buf, len);
        }
        break;

      case EVT_RESPAWN: {
        // Broadcast to all clients (no vision cull) so out-of-range players
        // clear their stale `collectedCells` Set entry — without this the
        // hex's icon never returns when they walk back into vision.
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"rsp\",\"q\":%d,\"r\":%d,\"res\":%d,\"amt\":%d}",
          ev.q, ev.r, ev.res, ev.amt);
        evTextAll(buf, len);
        LOG_VERBOSE("EVT rsp q=%d r=%d res=%d amt=%d (broadcast)",
                    (int)ev.q, (int)ev.r, (int)ev.res, (int)ev.amt);
        break;
      }

      case EVT_MOVE:
        LOG_VERBOSE("EVT mv pid=%d ->(%d,%d) rad=%d explo=%d ap=%d trk=%d",
                    (int)ev.pid, (int)ev.q, (int)ev.r,
                    (int)ev.radR, (int)ev.exploD, (int)ev.moveAP, (int)ev.amt);
        // "d": the side stepped through (movePlayer() stores it +1 in res), so
        // every client knows which way this step went -- the trail it draws
        // points that way (trails.hpp, data/trail-field.js). -1 if unknown.
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"mv\",\"pid\":%d,\"q\":%d,\"r\":%d,\"d\":%d,\"radd\":%d,\"rad\":%d,\"exploD\":%d,\"ap\":%d,\"trk\":%d,\"dp\":%d}",
          ev.pid, ev.q, ev.r, (int)ev.res - 1, (int)ev.radD, (int)ev.radR, (int)ev.exploD, (int)ev.moveAP, (int)ev.amt, (int)ev.depth);
        evTextAll(buf, len);
        break;

      // ── Bunker tunnels ──
      // q/r are the SURFACE hatch in both cases (the player's q/r never
      // leave the surface board), so the client can draw a "went below here"
      // marker without needing the tunnel board at all.
      case EVT_TUNNEL_ENTER:
      case EVT_TUNNEL_EXIT: {
        bool down = (ev.type == EVT_TUNNEL_ENTER);
        Log.notice("EVT tun_%s pid=%d hatch=%d at (%d,%d) ap=%d",
                   down ? "in" : "out", (int)ev.pid, (int)ev.amt,
                   (int)ev.q, (int)ev.r, (int)ev.moveAP);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"%s\",\"pid\":%d,\"q\":%d,\"r\":%d,\"hatch\":%d,\"ap\":%d}",
          down ? "tun_in" : "tun_out", ev.pid, ev.q, ev.r, (int)ev.amt, (int)ev.moveAP);
        evTextAll(buf, len);
        // Going down gets the nest on the LCD (ui-fx.hpp) -- the spiders -- at
        // most every three minutes. Captioned but not chronicled: survivors go
        // up and down all game, and a line per hatch would bury the book.
        // Coming back up, one of the small ones comes with them.
        if (down)
          fxCue(FXK_BELOW, (int8_t)ev.pid, K10_SAY("goes down into the dark.",
                                                   "climbs down. Something below moves.",
                                                   "drops through the hatch, into the dark."));
        else
          fxCue(FXK_CRAWL, (int8_t)ev.pid);
        sndStory(SS_TUNNEL, down ? 1 : 0);
        break;
      }

      case EVT_JOINED: {
        Log.notice("EVT join pid=%d", (int)ev.pid);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"join\",\"pid\":%d}", ev.pid);
        evTextAll(buf, len);
        const char* jl = K10_SAY("takes up the road with us.",
                                 "arrives out of the haze, still walking.",
                                 "falls in with the line of march.");
        k10LogAdd(jl, (int8_t)ev.pid, TONE_GOOD, GLY_ARRIVE);
        fxCue(FXK_JOIN, (int8_t)ev.pid, jl);   // their name, cut in (ui-fx.hpp)
        sndStory(SS_JOIN, ev.pid);             // a radio blip, their signature, the radio voice
        break;
      }

      case EVT_LEFT: {
        Log.notice("EVT left pid=%d", (int)ev.pid);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"left\",\"pid\":%d}", ev.pid);
        evTextAll(buf, len);
        k10LogAdd(K10_SAY("walks out and does not look back.",
                          "is gone before the fire burns down.",
                          "leaves an empty place at the watch."),
                  (int8_t)ev.pid, TONE_PLAIN, GLY_DEPART);
        sndStory(SS_LEFT, ev.pid);
        break;
      }

      case EVT_REFUEL: {
        // Everyone: each client kick-starts a stalled bike for whoever it
        // was (renderer.js, off the tick's "uf"); the rider also gets the log
        // line and the AP. The box plays the kicks and the engine catching --
        // the Rust Rocket's too, which has no bike on the map but an engine.
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"refuel\",\"pid\":%d,\"it\":%d,\"apd\":%d,\"ap\":%d,\"unf\":%d}",
          ev.pid, (int)ev.res, (int)ev.amt, (int)ev.moveAP, (int)ev.dawnUnfuelled);
        evTextAll(buf, len);
        sndStory(SS_KICKSTART, ev.pid);
        break;
      }

      case EVT_DAWN: {
        Log.notice("EVT dawn day=%d pid=%d f=%d w=%d ll=%d ap=%d",
                   (int)ev.dawnDay, (int)ev.pid, (int)ev.dawnF,
                   (int)ev.dawnW, (int)ev.dawnLL, (int)ev.dawnAP);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"dawn\",\"pid\":%d,\"day\":%d,"
          "\"f\":%d,\"w\":%d,\"ll\":%d,\"ap\":%d,\"dll\":%d,\"fth\":%d,\"wth\":%d,"
          "\"rad\":%d,\"expd\":%d,\"air\":%d,\"wnd\":[%d,%d],\"unf\":%d}",
          ev.pid, (int)ev.dawnDay,
          (int)ev.dawnF, (int)ev.dawnW, (int)ev.dawnLL,
          (int)ev.dawnAP, (int)ev.dawnLLDelta,
          (int)ev.dawnFth, (int)ev.dawnWth,
          (int)ev.radR, (int)ev.dawnExpD, (int)ev.dawnAirD,
          (int)ev.dawnWndMin, (int)ev.dawnWndMaj,
          (int)ev.dawnUnfuelled);
        evTextAll(buf, len);
        sndDawn((uint16_t)ev.dawnDay);   // "day N", then the roll call -- once a day (ui-audio.hpp)
        // Chronicle — only once per day (pid==0 guards double-logging: dawn fires once per player)
        if (ev.pid == 0) {
          char lb[48];
          snprintf(lb, sizeof(lb),
                   K10_SAY("Day %d comes up grey over the waste.",
                           "Day %d. Thin light, and we are still here.",
                           "Another sun. Day %d begins."),
                   (int)ev.dawnDay);
          k10LogAdd(lb, -1, TONE_PLAIN, GLY_DAWN);
          fxCue(FXK_DAWN, -1, lb, nullptr, (uint16_t)ev.dawnDay);   // the chapter card
        }
        // Bad air is per-survivor, not per-day, so it sits outside the pid==0
        // guard -- two sleepers in the tunnels each get their own line. The
        // mark is the chem one: down there it is the same complaint.
        if (ev.dawnAirD < 0) {
          k10LogAdd(K10_SAY("wakes in the dark with burning lungs.",
                            "breathed bunker air all night and paid for it.",
                            "coughs the tunnel up and looks the worse for it."),
                    (int8_t)ev.pid, TONE_ILL, GLY_CHEM);
        }
        // Slept out in it, and lived (a death at dawn has the Doom's laugh).
        if (ev.dawnRough && ev.dawnLL > 0 && ev.pid < MAX_PLAYERS && ++roughN &&
            esp_random() % roughN == 0) {
          roughWho = (int8_t)ev.pid; roughWhere = ev.dawnRough; roughDay = ev.dawnDay;
        }
        break;
      }

      case EVT_DUSK:
        Log.notice("EVT dusk pid=%d out=%d dn=%d tot=%d ll=%d",
                   (int)ev.pid, (int)ev.actOut, (int)ev.actDn,
                   (int)ev.actTot, (int)ev.actNewLL);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"dusk\",\"pid\":%d,\"out\":%d,"
          "\"dn\":%d,\"tot\":%d,\"ll\":%d,\"lld\":%d,\"rad\":%d}",
          ev.pid, (int)ev.actOut,
          (int)ev.actDn, (int)ev.actTot,
          (int)ev.actNewLL, (int)ev.actLLD, (int)ev.radR);
        evTextAll(buf, len);
        break;

      case EVT_ACTION: {
        static const char* ACT_SHORT[8] = {"FORAGE","WATER","TREAT","SCAV","SHELTER","CRAFT","SURVEY","REST"};
        const char* aShort = (ev.actType < 8) ? ACT_SHORT[ev.actType] : "?";
        Log.notice("EVT act pid=%d type=%s(%d) out=%d ll=%d ap=%d fd=%d wd=%d scoreD=%d",
                   (int)ev.pid, aShort, (int)ev.actType, (int)ev.actOut,
                   (int)ev.actNewLL, (int)ev.actNewAP,
                   (int)ev.actFoodD, (int)ev.actWatD, (int)ev.actScoreD);
        // Chronicle — REST has no failure state, so it stays neutral ink.
        // The mark in the margin follows the work, not the outcome — a failed
        // forage is still a forage. Index matches ACT_SHORT above.
        static const uint8_t ACT_GLYPH[8] = {
          GLY_FORAGE, GLY_WATER, GLY_MEDIC, GLY_SALVAGE,
          GLY_SHELTER, GLY_CRAFT, GLY_SCOUT, GLY_REST,
        };
        if (ev.actType == 2 && ev.actTgt != ev.pid && ev.actOut != AO_BLOCKED) {
          // TREAT on someone else: the chronicle names the patient too.
          k10LogAdd(ev.actOut == AO_FAIL
                      ? K10_SAY("works over \x01 and cannot close it.",
                                "runs out of cloth before \x01 stops bleeding.")
                      : K10_SAY("patches \x01 up and it holds.",
                                "kneels by \x01 and does the stitching.",
                                "spends their own medicine on \x01."),
                    (int8_t)ev.pid, ev.actOut == AO_FAIL ? TONE_ILL : TONE_GOOD,
                    GLY_MEDIC, (int8_t)ev.actTgt);
        } else {
          k10LogAdd(actProse(ev.actType, ev.actOut), (int8_t)ev.pid,
                    (ev.actType == 7) ? TONE_PLAIN : (ev.actOut ? TONE_GOOD : TONE_ILL),
                    (ev.actType < 8) ? ACT_GLYPH[ev.actType] : GLY_NONE);
        }
        // A craft is decorated on the LCD (ui-fx.hpp, the commendation). The
        // one cue whose caption is not the chronicle's line: it is what was
        // made, because that is what the certificate cites.
        if (ev.actType == 5 && ev.actOut == AO_SUCCESS) {
          const RecipeDef* rd = getRecipeDef(ev.actRecipe);
          fxCue(FXK_CRAFTED, (int8_t)ev.pid, rd ? rd->name : nullptr, nullptr, ev.actRecipe);
        }
      }
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"act\",\"pid\":%d,\"a\":%d,\"out\":%d,"
          "\"ap\":%d,\"ll\":%d,\"fd\":%d,\"wd\":%d,\"lld\":%d,"
          "\"dn\":%d,\"tot\":%d,\"radd\":%d,\"rad\":%d,\"cnd\":%d,\"sd\":%d,"
          "\"md\":%d,\"wnd\":[%d,%d],\"scoreD\":%d,\"ar\":%d,\"bw\":%d,\"tg\":%d}",
          ev.pid, (int)ev.actType, (int)ev.actOut,
          (int)ev.actNewAP, (int)ev.actNewLL,
          (int)ev.actFoodD, (int)ev.actWatD, (int)ev.actLLD,
          (int)ev.actDn, (int)ev.actTot,
          (int)ev.radD, (int)ev.radR,
          (int)ev.actCnd, (int)ev.actScrapD,
          (int)ev.actMedD, (int)ev.actWndMin, (int)ev.actWndMaj,
          (int)ev.actScoreD, (int)ev.actRecipe, (int)ev.actWhy, (int)ev.actTgt);
        evTextAll(buf, len);
        break;

      case EVT_DOWNED: {
        Log.warning("EVT downed pid=%d wsId=%u cause=%s lobby-moved",
                    (int)ev.pid, (unsigned)ev.evWsId, dcName(ev.res));
        // 1. Send targeted "downed" message to the player's client. "cause" is
        //    set at the site that took the last LL (DC_* in the .ino), so
        //    nothing has to infer it from the events around the death.
        {
          len = snprintf(buf, sizeof(buf), "{\"t\":\"ev\",\"k\":\"downed\",\"pid\":%d,\"cause\":\"%s\"}",
                         (int)ev.pid, dcName(ev.res));
          if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) {
            evTextTo(cl, buf, len);
          }
        }
        // 2. Broadcast EVT_LEFT so all clients remove the player icon. The
        //    cause rides here too: "downed" is unicast, so without it only the
        //    victim ever learns what killed them.
        len = snprintf(buf, sizeof(buf), "{\"t\":\"ev\",\"k\":\"left\",\"pid\":%d,\"cause\":\"%s\"}",
                       (int)ev.pid, dcName(ev.res));
        evTextAll(buf, len);
        // 3. Reset slot so it's available for re-pick; move client back to lobby.
        //    Take the name on the way past -- the slot is about to be handed to
        //    whoever picks it up next, and the death screen wants who it was.
        //    Everything they carried stays on the hex where they fell
        //    (dropRemains, inventory_items.hpp) for anyone to take.
        //    This take used to be 20 ms, and deaths come at dawn, when
        //    saveGame() held G.mutex for ~270 ms of SD writes: it missed on 32
        //    of 32 deaths (bots/wroom_swarm, 2026-10-23). The client went to
        //    the lobby anyway and its seat stayed "connected" on a socket that
        //    was still alive -- its re-pick was refused slot_taken, the dead
        //    seat counted against MAX_SEATED, and only the ghost reaper, 8 s
        //    after that socket finally closed, gave it back. Saves now hold
        //    the mutex for the staging only (save-stage.hpp); the longer wait
        //    is the backstop, since a seat that is not released here is lost.
        char downedName[16] = {0};
        bool fellWithStuff = false;
        int  fellQ = 0, fellR = 0;
        bool released = false;
        // And a ghost rises off the body (ghosts.hpp). Only here: a seat whose
        // release is deferred below leaves no ghost, as it leaves no line.
        int  ghostSlot = -1;
        bool ghostHoardDropped = false;
        char ghostName[12] = {0};
        if (xSemaphoreTake(G.mutex, pdMS_TO_TICKS(250)) == pdTRUE) {
          released = true;
          Player& p = G.players[ev.pid];
          // A death the scene itself dealt was ended in encRunChoice. One
          // still open here came from outside it (a dawn drain, an item, the
          // ecology): close it before the seat goes, or the next survivor in
          // this seat inherits it -- refused "in_enc" until dawn, and able to
          // bank the dead one's haul. Not the scene's doing, so the place
          // stays, as at dawn.
          if (encounters[ev.pid].active) endEncounter(ev.pid, ENC_END_DOWNED, /*restorePoi=*/true);
          memcpy(downedName, p.name, sizeof(downedName));
          downedName[sizeof(downedName) - 1] = '\0';
          fellWithStuff = dropRemains(ev.pid);
          ghostSlot = ghostRise(ev.pid, &ghostHoardDropped);
          memcpy(ghostName, ghosts[ghostSlot].name, sizeof(ghostName));
          fellQ = p.q; fellR = p.r;
          p.connected  = false;
          p.wsClientId = 0;
          p.resting    = false;  // clear stale resting flag on disconnect
          G.connectedCount--;
          xSemaphoreGive(G.mutex);
        }
        if (!released) {
          downedSeatPending[ev.pid] = ev.evWsId;   // refreshWsLiveness() frees it within a second
          Log.error("EVT downed pid=%d: G.mutex held >250 ms -- seat release deferred", (int)ev.pid);
        }
        if (fellWithStuff) {
          broadcastGroundUpdate(fellQ, fellR, "fell", ev.pid);
          saveAfterDrain = true;   // once, after the drain loop -- SD writes are slow
        } else if (ghostHoardDropped) {
          broadcastGroundUpdate(-1, -1);   // the oldest ghost faded to make room, and left its hoard
          saveAfterDrain = true;
        }
        if (ghostSlot >= 0) {
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"ghost\",\"w\":\"rise\",\"g\":%d,\"src\":%d,\"pid\":-1,\"q\":%d,\"r\":%d,\"name\":\"%s\"}",
            ghostSlot, (int)ev.pid, fellQ, fellR, ghostName);
          evTextAll(buf, len);
          saveAfterDrain = true;
        }
        if (!downedName[0])
          snprintf(downedName, sizeof(downedName), "Walker %d", (int)ev.pid + 1);
        // The chronicle gets its line, and the panel gets given over to the
        // Doom, laughing, for six seconds -- see ui-death.hpp. Which laugh is
        // the takeover's to pick; the speaker (SS_DOWNED) and the TV (the fx
        // ring's arg) are handed the same one, so all three keep time.
        k10LogAdd(K10_SAY("goes down, and does not get up.",
                          "is finished. The waste keeps them."),
                  (int8_t)ev.pid, TONE_ILL, GLY_DEATH);
        const uint8_t laugh = DeathUI::begin(downedName, "does not come out standing.", (uint8_t)ev.pid);
        fxCue(FXK_DOWNED, (int8_t)ev.pid, nullptr, nullptr, laugh);   // the knock the laugh comes on
        taskENTER_CRITICAL(&evtMux);
        for (int i = 0; i < MAX_PLAYERS; i++) {
          if (!lobbyIds[i]) { lobbyIds[i] = ev.evWsId; break; }
        }
        taskEXIT_CRITICAL(&evtMux);
        // 4. Tell all lobby clients (including the downed player) archetypes now available
        broadcastLobbyUpdate();
        sndStory(SS_DOWNED, ev.pid, laugh);   // the flatline, the laugh, the elegy on their signature
        ledPerish();  // red heartbeat across all 3 lamps — see ui-leds.hpp
        break;
      }

      case EVT_REGEN: {
        // Regen requested — generateMap() already called on Core 1 before enqueue
        // Broadcast regen event then send full syncs to all connected clients
        len = snprintf(buf, sizeof(buf), "{\"t\":\"ev\",\"k\":\"regen\"}");
        evTextAll(buf, len);
        sndStory(SS_REGEN);
        // Queued, not sent here: five syncs at once is the burst that
        // aborted the board (network-sync.hpp "Sync pacing").
        int synced = 0;
        for (const auto& cl : ws.getClients()) {
          uint32_t cid = cl.id();
          int slot = findSlot(cid);
          if (slot >= 0) { queueSync(cid, slot); synced++; }
        }
        Log.notice("EVT regen - full sync queued for %d clients", synced);
        break;
      }

      case EVT_TRADE_OFFER: {
        Log.notice("EVT trd_off from=%d to=%d give=[%d,%d,%d,%d,%d] want=[%d,%d,%d,%d,%d]",
                   (int)ev.pid, (int)ev.tradeTo,
                   ev.tradeGive[0], ev.tradeGive[1], ev.tradeGive[2],
                   ev.tradeGive[3], ev.tradeGive[4],
                   ev.tradeWant[0], ev.tradeWant[1], ev.tradeWant[2],
                   ev.tradeWant[3], ev.tradeWant[4]);
        char tbuf[192]; int tlen;
        tlen = snprintf(tbuf, sizeof(tbuf),
          "{\"t\":\"ev\",\"k\":\"trd_off\","
          "\"from\":%d,\"to\":%d,"
          "\"give\":[%d,%d,%d,%d,%d],"
          "\"want\":[%d,%d,%d,%d,%d]}",
          (int)ev.pid, (int)ev.tradeTo,
          ev.tradeGive[0], ev.tradeGive[1], ev.tradeGive[2],
          ev.tradeGive[3], ev.tradeGive[4],
          ev.tradeWant[0], ev.tradeWant[1], ev.tradeWant[2],
          ev.tradeWant[3], ev.tradeWant[4]);
        evTextAll(tbuf, tlen);
        k10LogAdd(K10_SAY("holds out a bargain to \x01.",
                          "names a price to \x01.",
                          "offers \x01 a trade and waits."),
                  (int8_t)ev.pid, TONE_PLAIN, GLY_TRADE, (int8_t)ev.tradeTo);
        break;
      }

      case EVT_TRADE_RESULT: {
        static const char* TRL[5] = {"?","DONE","DECLINED","EXPIRED","FAILED"};
        Log.notice("EVT trd_res from=%d to=%d result=%s item=%d n=%d",
                   (int)ev.pid, (int)ev.tradeTo,
                   (ev.tradeResult < 5) ? TRL[ev.tradeResult] : "?",
                   (int)ev.tradeItem, (int)ev.tradeItemQty);
        // "item"/"n" only ride along on a caravan purchase (car_buy) — a
        // survivor↔survivor trade keeps the original three-field shape.
        char tbuf[128]; int tlen;
        tlen = snprintf(tbuf, sizeof(tbuf),
          "{\"t\":\"ev\",\"k\":\"trd_res\","
          "\"from\":%d,\"to\":%d,\"res\":%d",
          (int)ev.pid, (int)ev.tradeTo, (int)ev.tradeResult);
        if (ev.tradeItem)
          tlen += snprintf(tbuf + tlen, sizeof(tbuf) - tlen,
                           ",\"item\":%d,\"n\":%d", (int)ev.tradeItem, (int)ev.tradeItemQty);
        tlen += snprintf(tbuf + tlen, sizeof(tbuf) - tlen, "}");
        evTextAll(tbuf, tlen);
        // The caravan isn't a player slot (CARAVAN_PID), so bookName() would
        // write \x01 as "Someone" — a purchase (the only caravan trade) gets
        // its own phrasing instead of the survivor↔survivor lines below.
        if (ev.tradeTo == CARAVAN_PID) {
          char kb[48];
          static const char* const BUY_V[] = { "buys", "haggles for", "bargains for" };
          const ItemDef* bd = getItemDef(ev.tradeItem);
          snprintf(kb, sizeof(kb), "%s %s at the caravan.",
                   k10Pick(BUY_V, 3), bd ? bd->name : "goods");
          k10LogAdd(kb, (int8_t)ev.pid, TONE_GOOD, GLY_CARAVAN);
          break;
        }
        const char* trProse;
        uint8_t     trTone;
        switch (ev.tradeResult) {
          case 1:  trProse = K10_SAY("and \x01 strike a bargain.",
                                     "and \x01 shake on it.");
                   trTone  = TONE_GOOD; break;
          case 2:  trProse = K10_SAY("is turned down flat by \x01.",
                                     "asks. \x01 says no.");
                   trTone  = TONE_PLAIN; break;
          case 3:  trProse = K10_SAY("waits on \x01. Nothing comes.",
                                     "lets the offer to \x01 go cold.");
                   trTone  = TONE_PLAIN; break;
          default: trProse = K10_SAY("and \x01 cannot make it work.",
                                     "and \x01 walk away from it.");
                   trTone  = TONE_ILL; break;
        }
        k10LogAdd(trProse, (int8_t)ev.pid, trTone, GLY_TRADE, (int8_t)ev.tradeTo);
        break;
      }

      case EVT_ENC_START:
        Log.notice("EVT enc_start pid=%d q=%d r=%d dp=%d trap=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.depth, (int)ev.amt);
        // amt = 1: a booby trap fired under a step (traps.hpp). It rides as
        // "trap" so every client can tell a door opened from a floor giving
        // way; "dp" as everywhere else, omitted on the surface. Broadcasting
        // a trap's q/r gives nothing away: it is not armed while a scene runs
        // (and nobody can see it who was not already standing there).
        if (ev.encOut)   // encOut = 1-4: one of VACANCY's parts opened on arrival (vacancy.hpp)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"vac\":%d}",
            ev.pid, (int)ev.q, (int)ev.r, (int)ev.encOut);
        else if (ev.res)   // res = 1-5: one of Machine Gun Kane's chapters opened on arrival (kane.hpp)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"kane\":%d}",
            ev.pid, (int)ev.q, (int)ev.r, (int)ev.res);
        else if (ev.encLab)   // 1-4: one of RUNAWAY SCIENCE's parts opened on arrival, always below (lab.hpp)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"dp\":1,\"lab\":%d}",
            ev.pid, (int)ev.q, (int)ev.r, (int)ev.encLab);
        else if (ev.encBonney)   // 1-2: a section of ONE-HAND BONNEY opened at her fire (bonney.hpp)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"bonney\":%d,\"apple\":%d,\"own\":%d}",
            ev.pid, (int)ev.q, (int)ev.r, (int)ev.encBonney, (int)ev.encBonApple, (int)ev.encBonOwn);
        else if (ev.encNc)   // 1-3: a Null Camp stage opened on arrival (nullcamp.hpp)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"nc\":%d}",
            ev.pid, (int)ev.q, (int)ev.r, (int)ev.encNc);
        else if (ev.amt)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"dp\":%d,\"trap\":1}",
            ev.pid, (int)ev.q, (int)ev.r, (int)ev.depth);
        else if (ev.depth)
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d,\"dp\":1}",
            ev.pid, (int)ev.q, (int)ev.r);
        else
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"enc_start\",\"pid\":%d,\"q\":%d,\"r\":%d}",
            ev.pid, (int)ev.q, (int)ev.r);

        evTextAll(buf, len);

        if (ev.encOut) {
          // A VACANCY part: under the sign, the desk, the corridor, Check-Out.
          static const char* const VAC_IN[4] = {
            "walks into a town under a pink sign.",
            "finds a front desk standing in the open.",
            "walks down a corridor too long for it.",
            "opens the register under the sign.",
          };
          k10LogAdd(VAC_IN[(ev.encOut - 1) % 4], (int8_t)ev.pid, TONE_OMEN, GLY_THRESHOLD);
        } else if (ev.res) {
          // A Kane chapter: the book says where they walked into his story.
          static const char* const KANE_IN[5] = {
            "finds where Kane sat the night.",
            "finds another of Kane's camps, and a coat left on purpose.",
            "finds Kane's tidiest camp, and a list.",
            "walks out onto the glass, toward the house.",
            "walks into Kane's firelight with empty hands.",
          };
          k10LogAdd(KANE_IN[(ev.res - 1) % 5], (int8_t)ev.pid, TONE_OMEN, GLY_THRESHOLD);
        } else if (ev.encLab) {
          // A clinic building: the ward, the pantry, his table, the second table.
          static const char* const LAB_IN[4] = {
            "opens a bunker door on a ward that bristles.",
            "walks the aisles of Gaunt's pantry.",
            "stands over a man who is only a head.",
            "lies down on the second table.",
          };
          k10LogAdd(LAB_IN[(ev.encLab - 1) % 4], (int8_t)ev.pid, TONE_OMEN, GLY_THRESHOLD);
        } else if (ev.encBonney) {
          // Bonney's fire: the first look, and supper.
          k10LogAdd(ev.encBonney == 1 ? "walks into a firelight that smells of hot fat. Something is turning on a spit."
                                      : "sits down to supper at Bonney's fire. The man on the spit says hello.",
                    (int8_t)ev.pid, TONE_OMEN, GLY_THRESHOLD);
        } else if (ev.amt) {
          // The LCD cuts to the wire parting (ui-fx.hpp section 13b); the
          // caption is this same sentence.
          const char* tl = K10_SAY("puts a foot down and hears it click.",
                                   "finds the wire the hard way.",
                                   "steps on something that was waiting.");
          k10LogAdd(tl, (int8_t)ev.pid, TONE_ILL, GLY_TRIP);
          fxCue(FXK_TRIPWIRE, (int8_t)ev.pid, tl);
        } else {
          k10LogAdd(K10_SAY("steps off the map and into the dark.",
                            "goes in where the light stops.",
                            "crosses the threshold alone."),
                    (int8_t)ev.pid, TONE_OMEN, GLY_THRESHOLD);
        }

        sndStory(SS_ENC_START, ev.pid);

        break;

      case EVT_ENC_RESULT: {
        {
          static const char* SK[5] = {"NAV","FORAGE","SCAV","SHELT","ENDURE"};
          Log.notice("EVT enc_res pid=%d skill=%s out=%d dn=%d total=%d ends=%d penLL=%d penRad=%d",
                     (int)ev.pid, (ev.encSkill < 5) ? SK[ev.encSkill] : "?",
                     (int)ev.encOut, (int)ev.encDN, (int)ev.encTotal,
                     (int)ev.encEnds, (int)ev.encPenLL, (int)ev.encPenRad);
        }
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"enc_res\",\"pid\":%d,\"out\":%d,\"skill\":%d,"
          "\"dn\":%d,\"tot\":%d,\"loot\":[%d,%d,%d,%d,%d],"
          "\"it\":%d,\"iq\":%d,\"it2\":%d,\"iq2\":%d,\"penLL\":%d,\"penRad\":%d,"
          "\"penRes\":[%d,%d,%d,%d,%d],\"penWnd\":[%d,%d],"
          "\"ends\":%d,\"as\":%d,\"rec\":%d,\"trap\":%d,\"sure\":%d}",
          ev.pid, (int)ev.encOut, (int)ev.encSkill,
          (int)ev.encDN, (int)ev.encTotal,
          ev.encLoot[0], ev.encLoot[1], ev.encLoot[2], ev.encLoot[3], ev.encLoot[4],
          (int)ev.encItemType, (int)ev.encItemQty,
          (int)ev.encItemType2, (int)ev.encItemQty2,
          (int)ev.encPenLL, (int)ev.encPenRad,
          ev.encPenRes[0], ev.encPenRes[1], ev.encPenRes[2], ev.encPenRes[3], ev.encPenRes[4],
          (int)ev.encPenWndMin, (int)ev.encPenWndMaj,
          (int)ev.encEnds, (int)ev.encAssist,
          (int)ev.encRecipe, (int)ev.amt, (int)ev.encSure);
        evTextAll(buf, len);
        // Success reads through the skill that carried it.
        static const char* ENC_WON[5] = {
          "picks the safe line through.",
          "reads the ground right and lives on it.",
          "gets the panel open and the dark gives.",
          "finds cover before it matters.",
          "takes it and keeps standing.",
        };
        if (ev.encOut && ev.encSure) {
          // Paid, not rolled ("sure", encRunChoice): nothing was risked.
          k10LogAdd("pays what was asked, and walks on lighter.", (int8_t)ev.pid, TONE_OMEN, GLY_LIGHT);
        } else if (ev.encOut) {
          const char* wl = ENC_WON[(ev.encSkill < 5) ? ev.encSkill : 0];
          k10LogAdd(wl, (int8_t)ev.pid, TONE_GOOD, GLY_LIGHT);
          // A win the numbers said was lost gets a panel. DN 10, not the
          // commendation's 8: DN 8 is a 58% roll at skill 1, so it cut in on
          // most deep caches and every trap past the door. DN 10 is ~28%.
          const bool longOdds = ev.encDN >= 10;
          if (longOdds) fxCue(FXK_LONGODDS, (int8_t)ev.pid, wl);
          sndStory(SS_ENC_WIN, ev.pid, longOdds);   // the long odds also get "that is correct"
        } else if (ev.encEnds && ev.amt) {
          // A trap went off on them (amt = 1, traps.hpp). It never takes the
          // last point of LL, so this is always the line for someone who is
          // still breathing -- just not walking well.
          const char* tl = K10_SAY("is caught and held while it bites.",
                                   "sets it off, and it does what it was built for.",
                                   "gets out of it. Most of them does.");
          k10LogAdd(tl, (int8_t)ev.pid, TONE_ILL, GLY_WOUND);
          fxCue(FXK_BEARTRAP, (int8_t)ev.pid, tl);   // the jaws (ui-fx.hpp section 13b), not WHAM
          sndStory(SS_ENC_THROWN, ev.pid);
        } else if (ev.encEnds) {
          const char* tl = K10_SAY("is thrown back into daylight, bleeding.",
                                   "comes out the way they went in, worse.");
          k10LogAdd(tl, (int8_t)ev.pid, TONE_ILL, GLY_WOUND);
          fxCue(FXK_THROWN, (int8_t)ev.pid, tl);
          sndStory(SS_ENC_THROWN, ev.pid);
        } else {
          k10LogAdd(K10_SAY("takes a hard turn and presses on.",
                            "is hurt by the place and stays in it."),
                    (int8_t)ev.pid, TONE_ILL, GLY_CLASH);
          sndStory(SS_ENC_HAZARD, ev.pid);
        }
        {
          // What the room actually cost, set down as plates beside the prose.
          uint8_t pi = (ev.pid < MAX_PLAYERS) ? ev.pid : 0;
          if (ev.encPenWndMin || ev.encPenWndMaj) {
            uint8_t pv[3] = { ev.encPenWndMin, ev.encPenWndMaj, pll[pi] };
            k10LogPlate(PLATE_WOUND, "hurt in the dark", (int8_t)ev.pid,
                        TONE_ILL, pv, 3);
          }
          if (ev.encPenRad > 0) {
            uint8_t pv[3] = { (uint8_t)ev.encPenRad, prad[pi], RAD_CRITICAL };
            k10LogPlate(PLATE_RAD, "", (int8_t)ev.pid, TONE_OMEN, pv, 3);
          }
          if (ev.encOut && ev.encDN >= 8) {
            char cb[48];
            snprintf(cb, sizeof(cb), "DN %u held", (unsigned)ev.encDN);
            uint8_t pv[1] = { AWD_LONG_ODDS };
            k10LogPlate(PLATE_AWARD, cb, (int8_t)ev.pid, TONE_GOOD, pv, 1);
          }
        }
        break;
      }

      case EVT_ENC_ASSIST: {
        // pid = the helper, amt = whose scene, res = the token, encAssist =
        // allies now behind that roll (handleMsg_enc_assist).
        Log.notice("EVT enc_ast helper=%d to=%d res=%d n=%d",
                   (int)ev.pid, (int)ev.amt, (int)ev.res, (int)ev.encAssist);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"enc_ast\",\"pid\":%d,\"to\":%d,\"res\":%d,\"n\":%d}",
          (int)ev.pid, (int)ev.amt, (int)ev.res, (int)ev.encAssist);
        evTextAll(buf, len);
        k10LogAdd(K10_SAY("steadies \x01 from the doorway.",
                          "presses supplies into \x01's hand.",
                          "keeps watch while \x01 works."),
                  (int8_t)ev.pid, TONE_GOOD, GLY_TRADE, (int8_t)ev.amt);
        break;
      }

      case EVT_ENC_BANK: {
        Log.notice("EVT enc_bank pid=%d q=%d r=%d scoreD=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.actScoreD);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"enc_bank\",\"pid\":%d,\"q\":%d,\"r\":%d,"
          "\"loot\":[%d,%d,%d,%d,%d],\"scoreD\":%d,\"recs\":%lu}",
          ev.pid, (int)ev.q, (int)ev.r,
          ev.encLoot[0], ev.encLoot[1], ev.encLoot[2], ev.encLoot[3], ev.encLoot[4],
          (int)ev.actScoreD, (unsigned long)ev.bankedRecipes);
        evTextAll(buf, len);
        if (ev.amt) {  // full clear bonus paid (handleMsg_enc_bank)
          char lb[48];
          snprintf(lb, sizeof(lb), "clears the place out entire. +%d.", (int)ev.actScoreD);
          k10LogAdd(lb, (int8_t)ev.pid, TONE_GOOD, GLY_HAUL);
          fxCue(FXK_CLEARED, (int8_t)ev.pid, lb);
          sndStory(SS_ENC_CLEARED, ev.pid);
        } else {
          k10LogAdd(K10_SAY("carries the haul back into the light.",
                            "brings out what the dark was keeping."),
                    (int8_t)ev.pid, TONE_GOOD, GLY_HAUL);
        }
        {
          // The tally gets its own plate, and a big one gets a commendation.
          unsigned all = 0;
          for (uint8_t i = 0; i < 5; i++) all += ev.encLoot[i];
          if (all > 0)
            k10LogPlate(PLATE_HAUL, "", (int8_t)ev.pid, TONE_GOOD, ev.encLoot, 5);
          char cb[48];
          if (ev.amt) {
            snprintf(cb, sizeof(cb), "cleared it, +%d", (int)ev.actScoreD);
            uint8_t pv[1] = { AWD_SWEPT };
            k10LogPlate(PLATE_AWARD, cb, (int8_t)ev.pid, TONE_GOOD, pv, 1);
          } else if (all >= HAUL_HEAVY) {
            snprintf(cb, sizeof(cb), "%u carried out", all);
            uint8_t pv[1] = { AWD_HEAVY };
            k10LogPlate(PLATE_AWARD, cb, (int8_t)ev.pid, TONE_GOOD, pv, 1);
          }
        }
        break;
      }

      case EVT_ENC_END: {
        static const char* REASON[ENC_END_COUNT] = {"hazard","abort","dawn","downed","disconnect","regen","escaped"};
        const char* reason = (ev.encOut < ENC_END_COUNT) ? REASON[ev.encOut] : "?";
        if (ev.encOut == ENC_END_DOWNED || ev.encOut == ENC_END_DISCONNECT)
          Log.warning("EVT enc_end pid=%d reason=%s", (int)ev.pid, reason);
        else
          Log.notice("EVT enc_end pid=%d reason=%s", (int)ev.pid, reason);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"enc_end\",\"pid\":%d,\"q\":%d,\"r\":%d,\"reason\":\"%s\"}",
          ev.pid, (int)ev.q, (int)ev.r, reason);
        evTextAll(buf, len);
        if (ev.encOut == ENC_END_ABORT) {
          k10LogAdd(K10_SAY("turns back before the dark takes more.",
                            "leaves it unfinished, and lives."),
                    (int8_t)ev.pid, TONE_PLAIN, GLY_DEPART);
        } else if (ev.encOut == ENC_END_DAWN) {
          k10LogAdd(K10_SAY("comes out of it as the sun does.",
                            "is still walking when the light finds them."),
                    (int8_t)ev.pid, TONE_PLAIN, GLY_DAWN);
        } else if (ev.encOut == ENC_END_DOWNED) {
          k10LogAdd(K10_SAY("does not come out standing.",
                            "falls in there, and the dark keeps it."),
                    (int8_t)ev.pid, TONE_ILL, GLY_DEATH);
        } else if (ev.encOut == ENC_END_ESCAPED) {
          k10LogAdd(K10_SAY("backs out of it with nothing, and all ten toes.",
                            "gets out the way they came, very slowly."),
                    (int8_t)ev.pid, TONE_PLAIN, GLY_DEPART);
        }
        break;
      }

      case EVT_TRAP: {
        // amt = TRAP_OUT_*. "known" is the escapee's alone -- the whole of
        // the trap design is that nobody else gets told where it is -- so it
        // is unicast to them; "sprung" and "spent" are broadcast so anyone
        // who knew about it stops drawing a trap that is not there any more.
        // The chronicle already has these beats from enc_res / enc_bank /
        // enc_end, so nothing is logged here.
        static const char* TOUT[3] = { "known", "sprung", "spent" };
        const char* out = (ev.amt < 3) ? TOUT[ev.amt] : "?";
        Log.notice("EVT trap pid=%d q=%d r=%d dp=%d out=%s",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.depth, out);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"trap\",\"pid\":%d,\"q\":%d,\"r\":%d,\"dp\":%d,\"out\":\"%s\"}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.depth, out);
        if (ev.amt == TRAP_OUT_KNOWN) {
          if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
        } else {
          evTextAll(buf, len);
        }
        break;
      }

      case EVT_WEATHER: {
        static const char* WX[6] = {"CLEAR","RAIN","STORM","CHEM","STRANGLE FOG","FOG"};
        Log.notice("EVT weather phase=%s ticks=%d",
                   (ev.q < 6) ? WX[ev.q] : "?", (int)ev.r);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"weather\",\"phase\":%d,\"ticks\":%d}",
          (int)ev.q, (int)ev.r);
        evTextAll(buf, len);
        // Weather is written as the world's own line — no name in front of it.
        static const char* WX_PROSE[6] = {
          "The sky clears. Small mercy, and brief.",
          "Rain comes in thin and cold.",
          "A storm walks in off the flats.",
          "The rain turns wrong. Chem burn.",
          "Strangle fog settles in the low ground.",
          "Fog closes the world to arm's length.",
        };
        // Index matches WX[] above; both fogs get the same mark.
        static const uint8_t WX_GLYPH[6] = {
          GLY_DAWN, GLY_RAIN, GLY_STORM, GLY_CHEM, GLY_FOG, GLY_FOG,
        };
        k10LogAdd(WX_PROSE[(ev.q < 6) ? ev.q : 0], -1,
                  (ev.q == 0) ? TONE_GOOD : TONE_OMEN,
                  WX_GLYPH[(ev.q < 6) ? ev.q : 0]);
        {
          // The LCD's panel for the new sky: storm and chem rain are events,
          // the fogs are the world closing in, rain and a clearing are just a
          // caption. Index matches WX[] above.
          static const uint8_t WX_FX[6] = {
            FXK_WEATHER, FXK_WEATHER, FXK_STORM, FXK_CHEM, FXK_FOG, FXK_FOG,
          };
          fxCue(WX_FX[(ev.q < 6) ? ev.q : 0], -1, WX_PROSE[(ev.q < 6) ? ev.q : 0]);
        }
        sndStory(SS_WEATHER, (uint8_t)ev.q);   // the sky's sound and line; the score follows the phase
        // Announce the new phase on the lamps in its own signature colour; the
        // ambient sky picks the phase up on the next updateLEDs() tick anyway.
        { uint8_t wr, wg, wb; weatherFlashColour((uint8_t)ev.q, wr, wg, wb);
          ledFlash(wr, wg, wb); }
        break;
      }
      case EVT_CARAVAN_TRADE: {
        Log.notice("EVT car_avail pid=%d", (int)ev.pid);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"car_avail\",\"pid\":%d}", (int)ev.pid);
        evTextAll(buf, len);
        k10LogAdd(K10_SAY("meets a caravan on the road.",
                          "falls in with traders for an hour."),
                  (int8_t)ev.pid, TONE_GOOD, GLY_CARAVAN);
        sndStory(SS_CARAVAN, ev.pid);   // the calliope and the barker
        break;
      }

      case EVT_FIRE_DAMAGE: {
        Log.notice("EVT fire_dmg pid=%d q=%d r=%d intensity=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"fire_dmg\",\"pid\":%d,\"q\":%d,\"r\":%d,\"intensity\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt);
        evTextAll(buf, len);
        {
          const char* fl = K10_SAY("is caught in the burn.",
                                   "walks into fire and wears it out.",
                                   "comes through the flames marked.");
          k10LogAdd(fl, (int8_t)ev.pid, TONE_ILL, GLY_FIRE);
          // amt 10 is the direct-strike sentinel (maybeIgniteLightning()):
          // that was lightning, not a fire, and the LCD says so.
          if (ev.amt == 10) fxCue(FXK_STRIKE, (int8_t)ev.pid,
                                  K10_SAY("is struck where they stand.",
                                          "takes the lightning full on."));
          else              fxCue(FXK_FIRE, (int8_t)ev.pid, fl);
          sndStory(SS_FIRE, ev.pid, ev.amt == 10);   // 10 = lightning: thunder, not flames
        }
        break;
      }

      case EVT_FIRE_SPREAD: {
        // Vision-culled: a fire's location is map information, and revealing
        // it to a player who hasn't explored that hex would leak outside
        // their fog of war — unlike EVT_FIRE_DAMAGE above (about a specific
        // player who is already there).
        LOG_VERBOSE("EVT fire_spread q=%d r=%d intensity=%d", (int)ev.q, (int)ev.r, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"fire_spread\",\"q\":%d,\"r\":%d,\"intensity\":%d}",
          (int)ev.q, (int)ev.r, (int)ev.amt);
        for (int i = 0; i < MAX_PLAYERS; i++) {
          if (!conn[i] || pdep[i]) continue;
          if (hexDistWrap(pq[i], pr[i], ev.q, ev.r) > visR[i]) continue;
          AsyncWebSocketClient* cl = ws.client(wsId[i]);
          if (cl) evTextTo(cl, buf, len);
        }
        break;
      }

      case EVT_FLOOD_WASHOUT: {
        // Vision-culled like EVT_FIRE_SPREAD above — a washed-out hex is map
        // information. amt/"intensity" here is the resulting terrain id, not
        // a flood intensity level: 3 (Marsh — dry ground pushed under by the
        // advancing edge) or 5 (Flooded District — a swamped hex that stayed
        // under long enough to fully drown, see spreadFlood()'s two-stage
        // progression). There's no "receded" sentinel the way fire has amt=0
        // for "just went out" — flood recession is a silent per-tick decay
        // with no broadcast-worthy moment.
        LOG_VERBOSE("EVT flood_washout q=%d r=%d terrain=%d", (int)ev.q, (int)ev.r, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"flood_washout\",\"q\":%d,\"r\":%d,\"intensity\":%d}",
          (int)ev.q, (int)ev.r, (int)ev.amt);
        for (int i = 0; i < MAX_PLAYERS; i++) {
          if (!conn[i] || pdep[i]) continue;
          if (hexDistWrap(pq[i], pr[i], ev.q, ev.r) > visR[i]) continue;
          AsyncWebSocketClient* cl = ws.client(wsId[i]);
          if (cl) evTextTo(cl, buf, len);
        }
        break;
      }

      case EVT_FLOOD_DAMAGE: {
        Log.notice("EVT flood_dmg pid=%d q=%d r=%d llLost=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res);
        // `intensity` stays the 10 sentinel the client already keys on;
        // `llLost` is additive and carries what the sweep actually cost, so
        // cause-of-death attribution reads it instead of assuming a constant.
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"flood_dmg\",\"pid\":%d,\"q\":%d,\"r\":%d,"
          "\"intensity\":%d,\"llLost\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt, (int)ev.res);
        evTextAll(buf, len);
        {
          const char* fl = K10_SAY("is swept off their feet by the flash flood.",
                                   "loses their footing as the ground gives way.",
                                   "goes under for a moment in the rising water.");
          k10LogAdd(fl, (int8_t)ev.pid, TONE_ILL, GLY_FLOOD);
          fxCue(FXK_FLOOD, (int8_t)ev.pid, fl);
          sndStory(SS_FLOOD, ev.pid);
        }
        break;
      }

      case EVT_DOOM_WARNING: {
        // Broadcast to everyone regardless of position — Creeping Doom is a
        // world-level threat, not a local one (per the spec). The K10 LED
        // already fired inline in resolveDoomProximity() (world-system.hpp);
        // the audio is not a one-shot any more but the distance-driven
        // ostinato in tickDoomAudio(), so this is just the log + WS notice.
        Log.notice("EVT doom_warn pid=%d", (int)ev.pid);
        len = snprintf(buf, sizeof(buf), "{\"t\":\"ev\",\"k\":\"doom_warn\",\"pid\":%d}", (int)ev.pid);
        evTextAll(buf, len);
        {
          const char* dl = K10_SAY("feels the Doom turn its head.",
                                   "goes quiet. Something out there noticed.");
          k10LogAdd(dl, (int8_t)ev.pid, TONE_OMEN, GLY_DOOM);
          fxCue(FXK_DOOM_EYE, (int8_t)ev.pid, dl);   // the eye strip
        }
        break;
      }

      case EVT_DOOM_ACT: {
        // amt = LL actually lost this act (0 or 1) — resource destruction
        // always happens at this awareness tier, LL loss only at 100.
        Log.notice("EVT doom_act pid=%d q=%d r=%d llLost=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"doom_act\",\"pid\":%d,\"q\":%d,\"r\":%d,\"llLost\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt);
        evTextAll(buf, len);
        {
          const char* dl = K10_SAY("loses something to the Doom.",
                                   "pays the Doom what it came for.");
          k10LogAdd(dl, (int8_t)ev.pid, TONE_OMEN, GLY_DOOM);
          fxCue(FXK_DOOM_ACT, (int8_t)ev.pid, dl);
        }
        break;
      }

      case EVT_GHOST: {
        // A ghost did something (ghosts.hpp): w = what, g = its slot, src =
        // the seat it rose from, pid = who it rides or rode (-1 nobody), res
        // = resource 1-5, n = tokens. No name: the client has it from world
        // "ghosts" (the slot is already empty by the time a fade drains).
        // Broadcast -- a haunting is everyone's business.
        const uint8_t what = ev.actType < 6 ? ev.actType : 0;
        const int     who  = ev.pid == GHOST_NONE ? -1 : (int)ev.pid;
        Log.notice("EVT ghost %s g=%d src=%d pid=%d (%d,%d) res=%d n=%d",
                   GHOST_WHAT[what], (int)ev.actOut, (int)ev.tradeTo, who, (int)ev.q, (int)ev.r,
                   (int)ev.res, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"ghost\",\"w\":\"%s\",\"g\":%d,\"src\":%d,\"pid\":%d,\"q\":%d,\"r\":%d,\"res\":%d,\"n\":%d}",
          GHOST_WHAT[what], (int)ev.actOut, (int)ev.tradeTo, who, (int)ev.q, (int)ev.r, (int)ev.res, (int)ev.amt);
        evTextAll(buf, len);
        if (what == GH_LATCH) {
          // The haunting starts with a jump scare: its face on the LCD
          // (FXK_GHOUL, the chronicle line as its caption), the groan, and the
          // terminal's joke about the new company (SS_GHOST picks one of
          // three); the lamps go cold for a moment.
          const char* line = K10_SAY("feels a cold hand settle on their pack.",
                                     "has a dead survivor riding on their back.");
          k10LogAdd(line, (int8_t)ev.pid, TONE_OMEN, GLY_DEATH);
          fxCue(FXK_GHOUL, (int8_t)ev.pid, line);
          sndStory(SS_GHOST, ev.pid, (uint8_t)(esp_random() & 0xFF));
          ledFlash(150, 170, 200);
        } else if (what == GH_LETGO && ev.res == GHOST_WARD_ITEM)
          k10LogAdd("puts the mask on. The ghost lets go and backs off.", (int8_t)ev.pid, TONE_GOOD, GLY_SETTLE);
        else if (what == GH_LETGO)
          k10LogAdd("walks into town. The ghost stays at the gate.", (int8_t)ev.pid, TONE_GOOD, GLY_SETTLE);
        else if (what == GH_FADE && ev.amt)
          k10LogAdd("A ghost thins to nothing, and drops what it stole.", -1, TONE_OMEN, GLY_DEATH);
        break;
      }

      case EVT_DSH: {
        // The Dshingus (dshingus.hpp): w = catch / spot / clear, pid = who,
        // src = the seat they caught it off (-1 = the band), d = days left,
        // day = today (a spot's stamp; the clients age spots off it).
        // Broadcast -- everybody wants to know who has it.
        const uint8_t what = ev.actType < 3 ? ev.actType : 0;
        const int     src  = ev.tradeTo == DSH_SRC_BAND ? -1 : (int)ev.tradeTo;
        Log.notice("EVT dsh %s pid=%d src=%d (%d,%d) d=%d",
                   DSH_WHAT[what], (int)ev.pid, src, (int)ev.q, (int)ev.r, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"dsh\",\"w\":\"%s\",\"pid\":%d,\"src\":%d,\"q\":%d,\"r\":%d,\"d\":%d,\"day\":%d}",
          DSH_WHAT[what], (int)ev.pid, src, (int)ev.q, (int)ev.r, (int)ev.amt, (int)G.dayCount);
        evTextAll(buf, len);
        if (what == DSH_EV_CATCH)
          k10LogAdd(src < 0 ? K10_SAY("caught the Dshingus off the band.", "has the Dshingus now. Thanks, Ron.")
                            : K10_SAY("caught the Dshingus off a friend.", "stood too close. Dshingus."),
                    (int8_t)ev.pid, TONE_OMEN, GLY_WOUND);
        else if (what == DSH_EV_CLEAR)
          k10LogAdd("is over the Dshingus at last.", (int8_t)ev.pid, TONE_GOOD, GLY_MEDIC);
        break;
      }

      case EVT_KANE_CALL: {
        // He asks before he fires (kane.hpp). res = line index the client
        // reduces mod its own table (KANE_LINES in data/game-data.js, the
        // road calls; KANE_CAMP_LINES for camp = 1) -- wordings never go on
        // the wire. Unicast: it is a question put to one survivor, and the
        // 15 seconds it buys are theirs to use. Nothing in the book: the
        // burst, if it comes, is the thing that happened.
        Log.notice("EVT kane_call pid=%d camp=%d", (int)ev.pid, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"kane_call\",\"pid\":%d,\"q\":%d,\"r\":%d,\"camp\":%d,\"idx\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt, (int)ev.res);
        if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
        break;
      }

      case EVT_KANE_FIRE: {
        // A burst (kane.hpp): q/r = the jeep, where the tracers start; the
        // target is pid. Broadcast -- everyone in sight sees the tracers.
        Log.notice("EVT kane_fire pid=%d from=(%d,%d) hits=%d lost=%d ll=%d",
                   (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt, (int)ev.res, (int)ev.actNewLL);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"kane_fire\",\"pid\":%d,\"q\":%d,\"r\":%d,\"hits\":%d,\"llLost\":%d,\"ll\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt, (int)ev.res, (int)ev.actNewLL);
        evTextAll(buf, len);
        if (ev.res)
          k10LogAdd(K10_SAY("is caught in the open by Kane's gun.",
                            "didn't have an answer for Kane.",
                            "learns why the brass is everywhere."),
                    (int8_t)ev.pid, TONE_ILL, GLY_GUNFIRE);
        else   // the panel reads the tone: OMEN is the miss, ILL the hit
          k10LogAdd(K10_SAY("hears Kane's rounds go past, close.",
                            "is shot at by the jeep, and missed."),
                    (int8_t)ev.pid, TONE_OMEN, GLY_GUNFIRE);
        break;
      }

      case EVT_KANE_ARC: {
        // amt = chapters read (1-5), res = ending (KANE_END_*). Broadcast:
        // the arc is the world's, and an ending retires the jeep for everyone.
        static const char* const ENDING[3] = { "none", "truth", "lie" };
        const char* endName = ENDING[ev.res < 3 ? ev.res : 0];
        Log.notice("EVT kane_arc pid=%d stage=%d ending=%s", (int)ev.pid, (int)ev.amt, endName);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"kane_arc\",\"pid\":%d,\"stage\":%d,\"ending\":\"%s\"}",
          (int)ev.pid, (int)ev.amt, endName);
        evTextAll(buf, len);
        static const char* const KANE_READ[4] = {
          "reads the back of a catalog page: NOT HER.",
          "reads a mother's note on a child's tag.",
          "reads Kane's rules, and the tally of his calls.",
          "reads the letter by her door. Saturday.",
        };
        if (ev.res == 1)
          k10LogAdd("tells Kane the truth. He walks into the glass.", (int8_t)ev.pid, TONE_OMEN, GLY_DEPART);
        else if (ev.res == 2)
          k10LogAdd("tells Kane she is waiting at the Seam. He goes.", (int8_t)ev.pid, TONE_OMEN, GLY_DEPART);
        else if (ev.amt >= 1 && ev.amt <= 4)
          k10LogAdd(KANE_READ[ev.amt - 1], (int8_t)ev.pid, TONE_OMEN, GLY_THRESHOLD);
        break;
      }

      case EVT_VAC: {
        // VACANCY (vacancy.hpp). amt = what happened (VAC_EV_*), res = rooms
        // left, q/r = the town. The hum is the sign talking to one survivor
        // under it -- unicast, res = which half they DO carry (bit 1 the
        // register, bit 2 the key); everything else is the world's.
        static const char* const VAC_WHAT[9] = { "?", "hook", "desk", "keys", "room", "saved", "fallen", "lost", "hum" };
        const char* what = VAC_WHAT[ev.amt < 9 ? ev.amt : 0];
        const int who = (ev.pid == 255) ? -1 : (int)ev.pid;
        Log.notice("EVT vac %s pid=%d town=(%d,%d) rooms=%d", what, who, (int)ev.q, (int)ev.r, (int)ev.res);
        if (ev.amt == VAC_EV_HUM) {
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"vac\",\"w\":\"hum\",\"pid\":%d,\"q\":%d,\"r\":%d,\"has\":%d}",
            who, (int)ev.q, (int)ev.r, (int)ev.res);
          if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
          break;
        }
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"vac\",\"w\":\"%s\",\"pid\":%d,\"q\":%d,\"r\":%d,\"rm\":%d}",
          what, who, (int)ev.q, (int)ev.r, (int)ev.res);
        evTextAll(buf, len);
        switch (ev.amt) {
          case VAC_EV_HOOK:  k10LogAdd("hears the town counting its chairs.", (int8_t)who, TONE_OMEN, GLY_THRESHOLD); break;
          case VAC_EV_DESK:  k10LogAdd("takes the register off the desk.", (int8_t)who, TONE_OMEN, GLY_HAUL); break;
          case VAC_EV_KEYS:  k10LogAdd("comes back out with the master key.", (int8_t)who, TONE_OMEN, GLY_HAUL); break;
          case VAC_EV_ROOM: {
            char lb[48];
            snprintf(lb, sizeof(lb), "Another house checks in. %d room%s left.", (int)ev.res, ev.res == 1 ? "" : "s");
            k10LogAdd(lb, -1, TONE_ILL, GLY_SETTLE);
            break;
          }
          case VAC_EV_SAVED:
            k10LogAdd("checks the whole town out. The sign dies.", (int8_t)who, TONE_GOOD, GLY_SETTLE);
            k10Play(MOTIF_POWER_DOWN);   // the tubes pop and the hum stops
            break;
          case VAC_EV_FALLEN:
            k10LogAdd("NO VACANCY. The town is full.", -1, TONE_ILL, GLY_DEATH);
            k10Play(MOTIF_ROTTEN_CHORD);
            break;
          case VAC_EV_LOST:
            k10LogAdd("The sign went out with the town.", -1, TONE_ILL, GLY_QUAKE);
            break;
        }
        break;
      }

      case EVT_FLARE: {
        // A Bright Bad Idea went up (handleMsg_use_item). Every phone draws
        // it, or the red glow it throws toward them (data/flare-field.js);
        // dp = 1 means it burns in a hand below ground, not in the sky.
        Log.notice("EVT flare pid=%d at (%d,%d) dp=%d", (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"flare\",\"pid\":%d,\"q\":%d,\"r\":%d,\"dp\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.amt);
        evTextAll(buf, len);
        break;
      }

      case EVT_NC: {
        // THE NULL CAMP (nullcamp.hpp). amt = what happened (NC_EV_*), q/r =
        // the camp. The hum is the camp heard by one survivor -- unicast,
        // "d" = hexes to it. A stage read is the world's: "st" = stages read.
        if (ev.amt == NC_EV_HUM) {
          Log.notice("EVT nc hum pid=%d camp=(%d,%d) d=%d", (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res);
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"nc\",\"w\":\"hum\",\"pid\":%d,\"q\":%d,\"r\":%d,\"d\":%d}",
            (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res);
          if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
          break;
        }
        Log.notice("EVT nc stage pid=%d camp=(%d,%d) st=%d", (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"nc\",\"w\":\"stage\",\"pid\":%d,\"q\":%d,\"r\":%d,\"st\":%d}",
          (int)ev.pid, (int)ev.q, (int)ev.r, (int)ev.res);
        evTextAll(buf, len);
        switch (ev.res) {
          case 1:  k10LogAdd("finds a grave in the sewn tent at the Null Camp. It is theirs.", (int8_t)ev.pid, TONE_OMEN, GLY_HAUL); break;
          case 2:  k10LogAdd("reads the roster at the Null Camp and counts twelve.", (int8_t)ev.pid, TONE_OMEN, GLY_HAUL); break;
          default: k10LogAdd("sounds the node at the Null Camp. It holds the note.", (int8_t)ev.pid, TONE_OMEN, GLY_HAUL); break;
        }
        break;
      }

      case EVT_LAB: {
        // RUNAWAY SCIENCE (lab.hpp). amt = what happened (LAB_EV_*), q/r =
        // the room, a G.tunnel cell. The call and the taunt are Gaunt talking to one
        // survivor -- unicast; "d" = hexes to his theatre, "has" = which
        // parts they DO carry (1 the Needlecap, 2 the Brine Heart, 4 the
        // Spine Wires). Everything else is the world's.
        static const char* const LAB_WHAT[8] = { "?", "call", "needle", "jar", "wires", "graft", "lost", "taunt" };
        const char* what = LAB_WHAT[ev.amt < 8 ? ev.amt : 0];
        const int who = (ev.pid == 255) ? -1 : (int)ev.pid;
        Log.notice("EVT lab %s pid=%d at=(%d,%d) res=%d", what, who, (int)ev.q, (int)ev.r, (int)ev.res);
        if (ev.amt == LAB_EV_CALL || ev.amt == LAB_EV_TAUNT) {
          len = snprintf(buf, sizeof(buf),
            "{\"t\":\"ev\",\"k\":\"lab\",\"w\":\"%s\",\"pid\":%d,\"q\":%d,\"r\":%d,\"%s\":%d}",
            what, who, (int)ev.q, (int)ev.r, ev.amt == LAB_EV_CALL ? "d" : "has", (int)ev.res);
          if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
          break;
        }
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"lab\",\"w\":\"%s\",\"pid\":%d,\"q\":%d,\"r\":%d,\"part\":%d}",
          what, who, (int)ev.q, (int)ev.r, (int)ev.res);
        evTextAll(buf, len);
        switch (ev.amt) {
          case LAB_EV_NEEDLE: k10LogAdd("comes out of the ward with a fist of needles, breathing.", (int8_t)who, TONE_OMEN, GLY_HAUL); break;
          case LAB_EV_JAR:    k10LogAdd("takes a heart off Gaunt's top shelf. It is still going.", (int8_t)who, TONE_OMEN, GLY_HAUL); break;
          case LAB_EV_WIRES:  k10LogAdd("pulls the wires out of Gaunt's neck. He keeps talking.", (int8_t)who, TONE_OMEN, GLY_HAUL); break;
          case LAB_EV_GRAFT:
            k10LogAdd("gets up off the second table with two hearts. Gaunt is still.", (int8_t)who, TONE_ILL, GLY_WOUND);
            k10Play(MOTIF_MUTANT_BREATH);   // the second heart catches
            break;
          case LAB_EV_LOST:
            k10LogAdd("Somewhere in Gaunt's clinic, something has grown back.", -1, TONE_OMEN, GLY_THRESHOLD);
            break;
        }
        break;
      }

      case EVT_BONNEY: {
        // ONE-HAND BONNEY (bonney.hpp). amt = what happened (BON_EV_*), q/r =
        // her fire, res = the item (0 = lint, or a real apple) or the call's
        // line index. The call and the pinch are one survivor's -- unicast;
        // the rest is the world's.
        static const char* const BON_WHAT[8] = { "?", "call", "pinch", "caught", "supper", "rescue", "bargain", "back" };
        const char* what = BON_WHAT[ev.amt < 8 ? ev.amt : 0];
        const int who = (ev.pid == 255) ? -1 : (int)ev.pid;
        Log.notice("EVT bonney %s pid=%d at=(%d,%d) res=%d", what, who, (int)ev.q, (int)ev.r, (int)ev.res);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"bonney\",\"w\":\"%s\",\"pid\":%d,\"q\":%d,\"r\":%d,\"%s\":%d}",
          what, who, (int)ev.q, (int)ev.r, ev.amt == BON_EV_CALL ? "i" : "item", (int)ev.res);
        if (ev.amt == BON_EV_CALL || ev.amt == BON_EV_PINCH) {
          if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
        } else {
          evTextAll(buf, len);
        }
        switch (ev.amt) {
          case BON_EV_PINCH:
            if (ev.res) k10LogAdd("shakes Bonney's one hand. Her other one goes through their pack.", (int8_t)who, TONE_ILL, GLY_TRADE);
            break;
          case BON_EV_CAUGHT:  k10LogAdd("catches a hand in their pack. It is not theirs.", (int8_t)who, TONE_GOOD, GLY_HAUL); break;
          case BON_EV_RESCUE:
            k10LogAdd("cuts a man down off Bonney's spit. He thanks them, smoking.", (int8_t)who, TONE_GOOD, GLY_HAUL);
            k10Play(MOTIF_ROTTEN_CHORD);   // she screams
            break;
          case BON_EV_BARGAIN: k10LogAdd("trades a toenail for the man on the spit. Bonney eats the apple.", (int8_t)who, TONE_ILL, GLY_WOUND); break;
          case BON_EV_BACK:    k10LogAdd("Near a town, a new fire is lit. Something is turning on it.", -1, TONE_OMEN, GLY_THRESHOLD); break;
        }
        break;
      }

      case EVT_TUNNEL_LIGHTS: {
        // A control-panel scene threw its switch (tunnels.hpp, "Section
        // lights"). Broadcast: everyone hears the bunker wake up, below or
        // not. The cells themselves -- which are lit, and in what order they
        // come on -- ride the vis disks pushed to everyone underground
        // (pushLitVisDisks) and every tsync after, as "lt".
        Log.notice("EVT tun_lit pid=%d section=%d panel=(%d,%d) banks=%d lit=%d/%d",
                   (int)ev.pid, (int)ev.amt, (int)ev.q, (int)ev.r, (int)ev.res,
                   (int)ev.actOut, (int)ev.actType);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"tun_lit\",\"pid\":%d,\"sec\":%d,\"q\":%d,\"r\":%d,\"banks\":%d,\"lit\":%d,\"of\":%d}",
          (int)ev.pid, (int)ev.amt, (int)ev.q, (int)ev.r, (int)ev.res, (int)ev.actOut, (int)ev.actType);
        evTextAll(buf, len);
        k10LogAdd(ev.actOut >= ev.actType && ev.actType
                    ? K10_SAY("throws the last switch. The whole bunker is lit.",
                              "brings the last lights on below. Nothing is dark down there now.")
                    : K10_SAY("finds the switch. The lights come on below, one after another.",
                              "turns the lights on in the tunnels. One of them will not settle.",
                              "wakes a section of the bunker. Clunk. Clunk. Clunk."),
                  (int8_t)ev.pid, TONE_OMEN, GLY_LIGHT);
        sndStory(SS_LIGHTS, ev.res);
        break;
      }

      case EVT_TUNNEL_TAUNT: {
        // res = line index the client reduces mod its own table length
        // (TUNNEL_TAUNTS, data/game-data.js) -- the 30 wordings never go on
        // the wire, so they can be reworded without reflashing.
        //
        // Unicast, which is the one place this differs from the Doom.
        // EVT_DOOM_TAUNT is broadcast because the party watching it single
        // somebody out IS the effect; this is a survivor's own second
        // thoughts about where they bedded down, and in a five-player game
        // with three of them underground, broadcasting would be three
        // streams of somebody else's doubt in everyone's log.
        Log.notice("EVT tun_taunt pid=%d wsId=%u", (int)ev.pid, (unsigned)ev.evWsId);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"tun_taunt\",\"pid\":%d,\"idx\":%d}",
          (int)ev.pid, (int)ev.res);
        if (AsyncWebSocketClient* cl = ws.client(ev.evWsId)) evTextTo(cl, buf, len);
        break;
      }

      case EVT_DOOM_TAUNT: {
        // amt = tier (0-3), res = line index the client reduces mod its own
        // table length (DOOM_TAUNTS, data/game-data.js) — the wording never
        // goes on the wire. Broadcast to everyone for the same reason
        // EVT_DOOM_WARNING is: the Doom is a world-level presence, and the
        // rest of the party hearing it single someone out is the point.
        Log.notice("EVT doom_taunt pid=%d tier=%d", (int)ev.pid, (int)ev.amt);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"doom_taunt\",\"pid\":%d,\"tier\":%d,\"idx\":%d}",
          (int)ev.pid, (int)ev.amt, (int)ev.res);
        evTextAll(buf, len);
        // The K10 whispers the same line every phone shows (DOOM_TAUNTS[tier][idx % 3]).
        sndStory(SS_DOOM_TAUNT, (uint8_t)ev.amt, (uint8_t)ev.res);
        switch (ev.amt) {
          // Each tier has its panel on the LCD (ui-fx.hpp): the eyes for the
          // scent, the claws for the rot, RUN for the hunt, and a caption
          // for the release.
          case 3: {
            const char* tl = K10_SAY("is being hunted. It has stopped tracking.",
                                     "is all it wants now. No trail, just them.");
            k10LogAdd(tl, (int8_t)ev.pid, TONE_OMEN, GLY_DOOM);
            fxCue(FXK_DOOM_HUNT, (int8_t)ev.pid, tl);
            break;
          }
          case 2: {
            const char* tl = K10_SAY("works, and the Doom unmakes it behind them.",
                                     "cannot keep anything it has decided to rot.");
            k10LogAdd(tl, (int8_t)ev.pid, TONE_OMEN, GLY_DOOM);
            fxCue(FXK_DOOM_ACT, (int8_t)ev.pid, tl);
            break;
          }
          case 1: {
            const char* tl = K10_SAY("left too much of themselves on the ground.",
                                     "has been noticed. The wind changed.");
            k10LogAdd(tl, (int8_t)ev.pid, TONE_OMEN, GLY_DOOM);
            fxCue(FXK_DOOM_EYE, (int8_t)ev.pid, tl);
            break;
          }
          default: {
            const char* tl = K10_SAY("feels the weight behind them lift.",
                                     "has slipped it, for now.");
            k10LogAdd(tl, (int8_t)ev.pid, TONE_GOOD, GLY_DOOM);
            fxCue(FXK_DOOM_LOST, (int8_t)ev.pid, tl);
            {
              uint8_t pv[1] = { AWD_OFF_SCENT };
              k10LogPlate(PLATE_AWARD, "Doom lost the trail",
                          (int8_t)ev.pid, TONE_GOOD, pv, 1);
            }
            break;
          }
        }
        break;
      }

      case EVT_DAMAGE: {
        // LL lost to a hazard with no event of its own (chem storm, fog, the
        // Wasteland Daisy's bite, the slime mould).
        Log.notice("EVT dmg pid=%d amt=%d cause=%s ll=%d",
                   (int)ev.pid, (int)ev.amt, dcName(ev.res), (int)ev.actNewLL);
        len = snprintf(buf, sizeof(buf),
          "{\"t\":\"ev\",\"k\":\"dmg\",\"pid\":%d,\"amt\":%d,\"cause\":\"%s\",\"ll\":%d}",
          (int)ev.pid, (int)ev.amt, dcName(ev.res), (int)ev.actNewLL);
        evTextAll(buf, len);
        // The bite gets a line in the book; the storm hazards are constant
        // enough that a line per tick would bury it.
        if (ev.res == DC_DAISY)
          k10LogAdd(K10_SAY("walks into the flowers, and they bite.",
                            "is bitten by something pale and pretty.",
                            "steps in the daisies. Teeth, in the middle."),
                    (int8_t)ev.pid, TONE_ILL, GLY_WOUND);
        // The slime: the first step gets a line, then only the run's later,
        // harder bites, so wading through it does not bury the book.
        else if (ev.res == DC_SLIME && (ev.amt == 1 || ev.amt >= 3))
          k10LogAdd(ev.amt == 1
                      ? K10_SAY("steps in the slime. It holds on.",
                                "walks into the mould. It is warm.",
                                "puts a foot in the purple. It drinks.")
                      : K10_SAY("wades deeper. The slime takes more.",
                                "keeps on through the mould. It eats.",
                                "will not get out of the slime."),
                    (int8_t)ev.pid, TONE_ILL, GLY_WOUND);
        break;
      }

      default:
        Log.error("EVT UNKNOWN type=%d pid=%d", (int)ev.type, (int)ev.pid);
        break;
    }
  }
  if (snapCount > 0) LOG_VERBOSE("drainEvents: dispatched=%d", snapCount);
  if (roughWho >= 0) roughSay(roughWho, roughWhere, roughDay);
  roughCueDue();
  // pendingCount was already reset to 0 inside the spinlock snapshot above.
  if (saveAfterDrain) requestSave();   // the Saver task writes it, outside this mutex hold
}
