"""THE NULL CAMP, walked to and played on a real board (nullcamp.hpp).

One raw socket, no fleet and no oracles: it takes a seat, reads where the
camp is from GET /state ("nc"), walks there greedily, and plays whatever
stage opens under it -- real rolls, so a hazard that ends the scene means
stepping off the hex and back on, as a player would.  It checks:

  * /state carries "nc" and the board speaks protocol 17 or later;
  * within NC_HUM_RANGE the camp hums (ev nc "hum"), unicast, once a day;
  * arriving opens stage st + 1 (enc_path "nc", biome meridian/null_camp),
    and GET /enc serves that file;
  * a scene read to its last node raises st (ev nc "stage") by exactly one;
  * after the third the camp opens nothing more.

The board has no staging hook, so the walk is real: --max-dist refuses a
spawn too far from the camp (restart the board for another world) rather
than spend the survivor's food on a forty-hex march.

    python nc_check.py [host[:port]] [--max-dist 14] [--timeout 900]

Every check prints ok/FAIL; the exit code is the number of failures.
Against the mock, stage the camp first with dbg_nc (see mock-server).
"""
import argparse
import asyncio
import json
import sys
import time
import urllib.request

import websockets

MAP_COLS, MAP_ROWS = 75, 57
DQ = (1, 1, 0, -1, -1, 0)
DR = (0, -1, -1, 0, 1, 1)
ACT_REST = 7
NC_STAGES, NC_HUM_RANGE = 3, 6
fails = 0


def check(label, cond, detail=""):
    global fails
    if cond:
        print(f"  ok   {label}", flush=True)
    else:
        fails += 1
        print(f"  FAIL {label}" + (f"  ({detail})" if detail else ""), flush=True)


def dist(q1, r1, q2, r2):
    best = 10 ** 6
    for oq in (-MAP_COLS, 0, MAP_COLS):
        for orr in (-MAP_ROWS, 0, MAP_ROWS):
            dq, dr = q2 + oq - q1, r2 + orr - r1
            best = min(best, (abs(dq) + abs(dr) + abs(dq + dr)) // 2)
    return best


class Board:
    def __init__(self, host):
        self.host = host
        self.ws = None
        self.rid = 0
        self.pid = -1
        self.inbox = []          # every message, in order
        self.cursor = 0

    def http(self, path):
        with urllib.request.urlopen(f"http://{self.host}{path}", timeout=10) as r:
            return json.loads(r.read().decode("utf-8"))

    def state(self):
        return self.http("/state")

    def me(self, st=None):
        return (st or self.state())["players"][self.pid]

    async def pump(self, wait=0.0):
        """Drain what has arrived (waiting up to `wait` for the first)."""
        try:
            while True:
                raw = await asyncio.wait_for(self.ws.recv(), timeout=wait if wait > 0 else 0.01)
                wait = 0.0
                try:
                    self.inbox.append(json.loads(raw))
                except (ValueError, TypeError):
                    pass
        except (asyncio.TimeoutError, TimeoutError):
            pass

    async def wait_for(self, pred, timeout):
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            for i in range(self.cursor, len(self.inbox)):
                if pred(self.inbox[i]):
                    self.cursor = i + 1
                    return self.inbox[i]
            await self.pump(0.2)
        return None

    def seen(self, pred, since=0):
        return [m for m in self.inbox[since:] if pred(m)]

    async def send(self, msg, timeout=4.0):
        """Send with a rid; returns the ack/nack (None if the board never replied)."""
        self.rid += 1
        rid = self.rid
        mark = len(self.inbox)
        await self.ws.send(json.dumps({**msg, "rid": rid}, separators=(",", ":")))
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            for m in self.inbox[mark:]:
                if m.get("t") in ("ack", "nack") and m.get("rid") == rid:
                    return m
            await self.pump(0.1)
        return None


def open_choices(node, me):
    """(ci, choice) for every choice this survivor may take, as the board rules it."""
    worn = set(me.get("equip") or [])
    pack = {t for t, n in zip(me.get("invType") or [], me.get("invQty") or []) if t and n}
    out = []
    for ci, ch in enumerate(node.get("choices") or []):
        req = ch.get("requires_item") or 0
        if req and req not in pack and req not in worn:
            continue
        out.append((ci, ch))
    return out


async def play_scene(b, path_msg, log):
    """Play the scene this enc_path opened to its end. Returns (reached_terminal, nodes)."""
    biome, eid = path_msg["biome"], path_msg["id"]
    enc = b.http(f"/enc?biome={biome}&id={eid}")
    key = path_msg.get("node") or enc["start_node"]
    walked = [key]
    for _ in range(40):
        node = enc["nodes"][key]
        me = b.me()
        if not me.get("encActive"):
            return False, walked
        opts = open_choices(node, me)
        if not node.get("choices"):
            r = await b.send({"t": "enc_bank"})
            log(f"       banked at {key}: {r and r.get('t')}")
            await b.wait_for(lambda m: m.get("k") in ("enc_bank", "enc_end") and m.get("pid") == b.pid, 5)
            return True, walked
        if not opts:
            log(f"       no open choice at {key}")
            await b.send({"t": "enc_abort"})
            return False, walked
        # Lowest risk first; a tie goes to a choice that leads somewhere new.
        ci, ch = min(opts, key=lambda o: (o[1].get("base_risk", 50), o[1].get("success_node") in walked))
        mark = len(b.inbox)
        r = await b.send({"t": "enc_choice", "ci": ci})
        if r is not None and r.get("t") == "nack":
            log(f"       choice {ci} at {key} refused: {r.get('why')}")
            await b.send({"t": "enc_abort"})
            return False, walked
        res = None
        t0 = time.monotonic()
        while res is None and time.monotonic() - t0 < 6:
            res = next((m for m in b.inbox[mark:] if m.get("k") == "enc_res" and m.get("pid") == b.pid), None)
            if res is None:
                await b.pump(0.2)
        if res is None:
            log(f"       no enc_res for choice {ci} at {key}")
            return False, walked
        if res.get("out"):
            key = ch["success_node"]
            walked.append(key)
        else:
            log(f"       failed {ch.get('hazard_id')} at {key} (risk {ch.get('base_risk')})")
            await b.pump(0.5)
            if not b.me().get("encActive"):
                return False, walked
    return False, walked


async def step_toward(b, tq, tr, avoid=None):
    """One greedy step toward (tq, tr). Returns 'moved', 'rest' (out of AP) or 'stuck'."""
    me = b.me()
    order = sorted(range(6), key=lambda d: dist((me["q"] + DQ[d]) % MAP_COLS, (me["r"] + DR[d]) % MAP_ROWS, tq, tr))
    for d in order[:4]:
        nq, nr = (me["q"] + DQ[d]) % MAP_COLS, (me["r"] + DR[d]) % MAP_ROWS
        if avoid and (nq, nr) == avoid:
            continue
        r = await b.send({"t": "m", "d": d})
        # "cooldown" is the board pacing steps, not a wall: the same step again.
        for _ in range(8):
            if r is None or r.get("why") != "cooldown":
                break
            await b.pump(0.5)
            r = await b.send({"t": "m", "d": d})
        if r is not None and r.get("t") == "ack":
            # The ack is the board's word that the step happened. /state can
            # lag it by a tick, and reading "not moved" there sent a second,
            # worse step in the same call.
            await b.pump(0.4)
            return "moved"
        if r is None:
            await b.pump(0.5)
            now = b.me()
            if (now["q"], now["r"]) != (me["q"], me["r"]) or now.get("encActive"):
                return "moved"
            continue
        if r.get("why") in ("no_ap", "resting", "no_mp"):
            return "rest"
    return "stuck"


async def rest_until_dawn(b, log):
    st = b.state()
    day = st["day"]
    await b.send({"t": "act", "a": ACT_REST, "ap": 1})
    t0 = time.monotonic()
    while time.monotonic() - t0 < 420:
        await b.pump(1.0)
        if b.state()["day"] != day:
            log(f"       dawn: day {day + 1}")
            return True
    return False


async def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", nargs="?", default="localhost:8765")
    ap.add_argument("--max-dist", type=int, default=14, help="refuse a spawn farther than this from the camp")
    ap.add_argument("--timeout", type=float, default=900.0)
    ap.add_argument("--verbose", action="store_true", help="log every step")
    ap.add_argument("--seat", type=int, default=-1, help="seat to take (default: the highest free)")
    args = ap.parse_args(argv)
    log = lambda s: print(s, flush=True)   # noqa: E731

    b = Board(args.host)
    st = b.state()
    nc = st.get("nc")
    check("/state carries the camp (\"nc\")", isinstance(nc, dict) and nc.get("q", -1) >= 0, str(nc))
    check("the board speaks protocol 17 or later", st.get("pv", 0) >= 17, f"pv {st.get('pv')}")
    if not isinstance(nc, dict) or nc.get("q", -1) < 0:
        return
    cq, cr = nc["q"], nc["r"]
    log(f"       camp at ({cq},{cr}), stages read {nc['st']}")

    b.ws = await websockets.connect(f"ws://{args.host}/ws", max_size=2 ** 22, ping_interval=20, ping_timeout=20)
    lobby = await b.wait_for(lambda m: m.get("t") in ("lobby", "full"), 10)
    avail = (lobby or {}).get("avail") or []
    check("a free seat", bool(avail), str(lobby)[:120])
    if not avail:
        return
    slot = args.seat if args.seat in avail else max(avail)
    await b.send({"t": "pick", "arch": slot}, timeout=8)
    sync = await b.wait_for(lambda m: m.get("t") == "sync", 10)
    b.pid = (sync or {}).get("id", slot) if isinstance((sync or {}).get("id"), int) else slot
    me = b.me()
    d0 = dist(me["q"], me["r"], cq, cr)
    log(f"       seated as pid {b.pid} at ({me['q']},{me['r']}), {d0} hexes from the camp")
    if d0 > args.max_dist:
        print(f"  SKIP spawned {d0} hexes out (> --max-dist {args.max_dist}): restart the board for another world")
        await b.ws.close()
        sys.exit(90)

    stage0 = nc["st"]
    day0 = st["day"]
    opened, read, scenes_other = [], [], 0
    t0 = time.monotonic()
    stuck = 0
    while time.monotonic() - t0 < args.timeout:
        await b.pump(0.05)
        st = b.state()
        me, cur = b.me(st), st["nc"]["st"]
        if me["ll"] <= 0:
            log("       the survivor is down")
            break
        if me.get("encActive"):
            path = next((m for m in reversed(b.inbox) if m.get("t") == "enc_path"), None)
            if path is None:
                await b.pump(1.0)
                continue
            b.inbox.append({"t": "_played"})          # a marker: this enc_path is spent
            if path.get("nc"):
                opened.append((path["nc"], cur, path.get("biome")))
                log(f"       stage {path['nc']} opened ({path.get('biome')}/{path.get('id')}), camp st {cur}")
                done, walked = await play_scene(b, path, log)
                await b.pump(0.8)
                after = b.state()["nc"]["st"]
                log(f"       ... {' > '.join(walked)}: {'read to the end' if done else 'ended early'}, camp st {after}")
                read.append((path["nc"], cur, after, done))
            else:
                scenes_other += 1
                log(f"       another scene on the way ({path.get('biome')}/{path.get('id')}): playing it out")
                await play_scene(b, path, log)
                await b.pump(0.5)
            # forget this enc_path so the next one is recognised
            b.inbox = [m for m in b.inbox if m.get("t") != "enc_path"]
            b.cursor = min(b.cursor, len(b.inbox))
            continue
        if cur >= NC_STAGES and (me["q"], me["r"]) == (cq, cr):
            break
        if (me["q"], me["r"]) == (cq, cr):
            # On the camp with no scene: a hazard threw us out (or the stage
            # was just read). Step off and back on.
            r = await step_toward(b, (cq + 2) % MAP_COLS, cr)
            if r == "rest" and not await rest_until_dawn(b, log):
                break
            continue
        r = await step_toward(b, cq, cr)
        if args.verbose:
            now = b.me()
            log(f"       step {r}: ({me['q']},{me['r']}) -> ({now['q']},{now['r']}) ap {now['ap']} "
                f"d {dist(now['q'], now['r'], cq, cr)}")
        if r == "rest":
            if not await rest_until_dawn(b, log):
                break
        elif r == "stuck":
            stuck += 1
            if stuck > 12:
                log("       cannot get closer (terrain)")
                break
            # Blocked on every side that helps: one step sideways, then try again.
            await step_toward(b, (me["q"] + (3 if stuck % 2 else -3)) % MAP_COLS, (me["r"] + 5) % MAP_ROWS)
        else:
            stuck = 0

    # ── what happened ──
    final = b.state()["nc"]["st"]
    hums = b.seen(lambda m: m.get("k") == "nc" and m.get("w") == "hum")
    stages = b.seen(lambda m: m.get("k") == "nc" and m.get("w") == "stage")
    if d0 > NC_HUM_RANGE:
        days = b.state()["day"] - day0 + 1
        check("the camp hummed on the way in, to us, at most once a day",
              1 <= len(hums) <= days and all(h.get("pid") == b.pid for h in hums),
              f"{len(hums)} hums in {days} days")
    check("arriving opened a stage", bool(opened), "never reached the camp")
    check("every stage opened was the one the camp was waiting on (st + 1)",
          all(n == st_ + 1 for n, st_, _b in opened), str(opened))
    check("its file is in the null_camp pool (meridian/null_camp)",
          all(bm == "meridian/null_camp" for _n, _s, bm in opened), str(opened))
    ended = [x for x in read if x[3]]
    check("a scene read to its last node raised st by exactly one",
          all(after == before + 1 for _n, before, after, _d in ended), str(read))
    check("a scene that ended early left st alone",
          all(after == before for _n, before, after, d in read if not d), str(read))
    check("one ev nc \"stage\" per stage read", len(stages) == final - stage0,
          f"{len(stages)} events, st {stage0} -> {final}")
    check(f"all {NC_STAGES} stages read", final >= NC_STAGES, f"st {final} after {time.monotonic() - t0:.0f} s")
    if final >= NC_STAGES:
        mark = len(b.inbox)
        await step_toward(b, (cq + 2) % MAP_COLS, cr)
        await step_toward(b, cq, cr)
        await b.pump(1.0)
        check("a finished camp opens nothing more",
              not b.seen(lambda m: m.get("t") == "enc_path" and m.get("nc"), mark))
    me = b.me()
    log(f"       survivor: ll {me['ll']} rad {me.get('rad')} score {me.get('score')} "
        f"pack {[t for t in me.get('invType', []) if t]}; other scenes on the way: {scenes_other}")
    await b.ws.close()
    print(f"{fails} failure(s)")


if __name__ == "__main__":
    asyncio.run(main())
    sys.exit(min(fails, 89))
