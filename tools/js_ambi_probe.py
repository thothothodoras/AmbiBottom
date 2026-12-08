#!/usr/bin/env python3
"""js_ambi_probe.py (2026-11-28) - READ-ONLY probe: does this TV compute Ambilight values for a BOTTOM side?
The 65OLED707 has LEDs on 3 sides; /ambilight/processed gives left 3 / top 8 / right 3. This reads, a few times
each, every Ambilight data endpoint JointSpace documents and reports per endpoint whether a «bottom» side with
values exists:
  GET /6/ambilight/topology        layers and positions per side
  GET /6/ambilight/measured        colours from the picture, BEFORE the Ambilight algorithm
  GET /6/ambilight/processed       after the algorithm / style (what the factory LEDs get)
  GET /6/ambilight/cached          the colours set by an app (mode «manual»)
  GET /6/ambilight/mode, /currentconfiguration, /power
Only GETs: nothing on the TV is changed. Needs the JointSpace credentials file (root-only), so:
    sudo python3 tools/js_ambi_probe.py
The credentials are never printed or written anywhere; the output file holds only the TV's Ambilight data.
Output: results/jointspace_probe/ambi_probe_<UTC>.json
    sudo python3 tools/js_ambi_probe.py --watch [minutes]
        (2026-11-28) every 2 s: topology + measured, one line per read, «BOTTOM!» when a bottom side appears -
        for changing a TV menu while watching (the TV menu is changed by you, never by this tool).
Best with a picture that differs top / bottom on the TV (e.g. the corner test picture: green top and bottom).
"""
import json
import os
import ssl
import sys
import time
import urllib.request
from datetime import datetime, timezone

TV = "192.0.2.10"
BASE = "https://%s:1926/6/" % TV
CREDS = "/var/lib/ambi-bridge-cpp/jointspace_credentials.json"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results", "jointspace_probe")
PATHS = ["ambilight/topology", "ambilight/measured", "ambilight/processed", "ambilight/cached",
         "ambilight/mode", "ambilight/currentconfiguration", "ambilight/power"]


def opener():
    c = json.load(open(CREDS))
    pm = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    pm.add_password(None, BASE, c["username"], c["password"])
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    return urllib.request.build_opener(urllib.request.HTTPSHandler(context=ctx),
                                       urllib.request.HTTPDigestAuthHandler(pm))


def get(op, path):
    req = urllib.request.Request(BASE + path, method="GET")
    for attempt in range(3):  # port 1926 sometimes stalls a handshake: wait and try again
        try:
            with op.open(req, timeout=20) as r:
                raw = r.read().decode("utf-8", "replace")
            break
        except Exception as e:  # noqa: BLE001
            if "404" in str(e):
                return {"_error": "404 (not on this TV)"}
            if attempt == 2 or "401" in str(e):
                return {"_error": str(e)[:120]}
            print("  %s: %s - again in 3 s" % (path, e))
            time.sleep(3)
    try:
        return json.loads(raw)
    except ValueError:
        return {"_raw": raw[:500]}


def sides(d):
    """{side: number of positions with values} for a layer1 / layer2 ... reply; topology is flat
    ({"layers": 1, "left": 3, "top": 8, "right": 3, "bottom": 0})."""
    out = {}
    if not isinstance(d, dict):
        return out
    if "layers" in d and any(k in d for k in ("left", "top", "right", "bottom")):
        return {f"topology.{k}": d[k] for k in ("left", "top", "right", "bottom") if isinstance(d.get(k), int)}
    for lk, layer in d.items():
        if not (isinstance(layer, dict) and lk.startswith("layer")):
            continue
        for side, pos in layer.items():
            if isinstance(pos, dict):
                out[f"{lk}.{side}"] = len(pos)
            elif isinstance(pos, int):
                out[f"{lk}.{side}"] = pos
    return out


def watch(op, minutes, log):
    print("watching topology + measured every 2 s for %.0f min (Ctrl+C stops) ..." % minutes)
    end, last = time.time() + minutes * 60, None
    while time.time() < end:
        topo, meas = get(op, "ambilight/topology"), get(op, "ambilight/measured")
        st, sm = sides(topo), sides(meas)
        line = "topology %s · measured %s" % (st or topo.get("_error", "?"), sm or meas.get("_error", "?"))
        has_bottom = any(k.endswith(".bottom") and v for k, v in {**st, **sm}.items())
        stamp = time.strftime("%H:%M:%S")
        if line != last or has_bottom:
            print(stamp, ("BOTTOM! " if has_bottom else "") + line)
            if has_bottom:
                print("   measured bottom:", json.dumps({k: v.get("bottom") for k, v in meas.items() if isinstance(v, dict)})[:400])
            last = line
        log.append({"t": stamp, "topology": topo, "measured": meas, "sides_topology": st, "sides_measured": sm,
                    "bottom": has_bottom})
        time.sleep(2)
    return log


def summary(log):
    """A short report of a --watch run (printed and saved with the reads)."""
    if not log:
        return {"reads": 0}
    errs = sum(1 for r in log if "_error" in r["topology"] or "_error" in r["measured"])
    topo_seen, meas_seen, changes, prev = [], [], [], None
    for r in log:
        t, m = json.dumps(r["sides_topology"], sort_keys=True), json.dumps(r["sides_measured"], sort_keys=True)
        if r["sides_topology"] and t not in topo_seen:
            topo_seen.append(t)
        if r["sides_measured"] and m not in meas_seen:
            meas_seen.append(m)
        if (t, m) != prev and (r["sides_topology"] or r["sides_measured"]):
            changes.append("%s topology %s · measured %s" % (r["t"], r["sides_topology"], r["sides_measured"]))
            prev = (t, m)
    bottoms = [r["t"] for r in log if r.get("bottom")]
    return {"from": log[0]["t"], "to": log[-1]["t"], "reads": len(log), "errors": errs,
            "topology_variants": [json.loads(x) for x in topo_seen], "measured_variants": [json.loads(x) for x in meas_seen],
            "bottom_seen": bool(bottoms), "bottom_first": bottoms[0] if bottoms else None, "bottom_reads": len(bottoms),
            "changes": changes[:20]}


def main():
    if not os.access(CREDS, os.R_OK):
        sys.exit("cannot read the credentials file: run with sudo")
    op = opener()
    if len(sys.argv) > 1 and sys.argv[1] == "--watch":
        minutes = float(sys.argv[2]) if len(sys.argv) > 2 else 10
        os.makedirs(OUT, exist_ok=True)
        log = []
        try:
            watch(op, minutes, log)
        except KeyboardInterrupt:
            print("stopped")
        sm = summary(log)
        print("\n---- summary ----")
        print("time        %s .. %s, %d reads, %d with errors (TV slow to answer)" % (sm.get("from"), sm.get("to"), sm["reads"], sm.get("errors", 0)))
        for v in sm.get("topology_variants", []):
            print("topology    %s" % v)
        for v in sm.get("measured_variants", []):
            print("measured    %s" % v)
        print("BOTTOM      %s" % ("YES, first at %s, in %d reads" % (sm["bottom_first"], sm["bottom_reads"]) if sm.get("bottom_seen") else "never seen"))
        if len(sm.get("changes", [])) > 1:
            print("changes:")
            for c in sm["changes"]:
                print("  " + c)
        fn = os.path.join(OUT, "ambi_watch_%s.json" % datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ"))
        with open(fn, "w") as f:
            json.dump({"summary": sm, "reads": log}, f, indent=1)
        try:
            st = os.stat(OUT)
            os.chown(fn, st.st_uid, st.st_gid)
        except OSError:
            pass
        print("saved", fn)
        return
    os.makedirs(OUT, exist_ok=True)
    res = {"tv": TV, "utc": datetime.now(timezone.utc).isoformat(), "reads": {}}
    for p in PATHS:
        reads = []
        for _ in range(3 if p in ("ambilight/measured", "ambilight/processed") else 1):
            reads.append(get(op, p))
            time.sleep(0.6)
        res["reads"][p] = reads
        last = reads[-1]
        if isinstance(last, dict) and "_error" in last:
            print("%-32s %s" % (p, last["_error"]))
        elif p in ("ambilight/topology", "ambilight/measured", "ambilight/processed", "ambilight/cached"):
            s = sides(last)
            bottom = {k: v for k, v in s.items() if k.endswith(".bottom") and v}
            print("%-32s sides %s -> bottom: %s" % (p, s or "(none)", bottom or "NONE"))
        else:
            print("%-32s %s" % (p, json.dumps(last)[:160]))
    fn = os.path.join(OUT, "ambi_probe_%s.json" % datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ"))
    with open(fn, "w") as f:
        json.dump(res, f, indent=1)
    try:  # the file belongs to the user, not to root
        st = os.stat(OUT)
        os.chown(fn, st.st_uid, st.st_gid)
    except OSError:
        pass
    print("saved", fn)


if __name__ == "__main__":
    main()
