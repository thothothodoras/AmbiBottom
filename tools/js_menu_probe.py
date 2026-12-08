#!/usr/bin/env python3
"""js_menu_probe.py (2026-11-23) - READ-ONLY probe: where does this TV keep the Ambilight brightness?

Reads the TV's JointSpace menu tree (GET /6/menuitems/settings/structure), finds every node under
Ambilight, reads their current values (POST /6/menuitems/settings/current = a query, changes nothing),
waits for you to change the Ambilight brightness on the TV, reads them again and prints what changed.
Also saves GET /6/ambilight/{mode,power,currentconfiguration}. Nothing on the TV is changed.

Needs the JointSpace credentials file (root-only), so: sudo python3 tools/js_menu_probe.py
The credentials are never printed or written anywhere; the output files hold only the TV's menu data.
"""
import json
import os
import ssl
import sys
import time
import urllib.request

TV = "192.0.2.10"
BASE = "https://%s:1926/6/" % TV
CREDS = "/var/lib/ambi-bridge-cpp/jointspace_credentials.json"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results", "jointspace_probe")


def opener():
    c = json.load(open(CREDS))
    pm = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    pm.add_password(None, BASE, c["username"], c["password"])
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    return urllib.request.build_opener(urllib.request.HTTPSHandler(context=ctx),
                                       urllib.request.HTTPDigestAuthHandler(pm))


def call(op, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method="POST" if data else "GET",
                                 headers={"Content-Type": "application/json"} if data else {})
    for attempt in range(3):  # the TV's port 1926 sometimes stalls a handshake: wait and try again
        try:
            with op.open(req, timeout=20) as r:
                raw = r.read().decode("utf-8", "replace")
            break
        except Exception as e:  # noqa: BLE001
            if attempt == 2 or "401" in str(e):
                raise
            print("  %s: %s - again in 3 s" % (path, e))
            time.sleep(3)
    try:
        return json.loads(raw)
    except ValueError:
        return {"_raw": raw}


def walk(n, path, out, inside):
    if not isinstance(n, dict):
        return
    name = str(n.get("string_id") or n.get("context") or n.get("node_id"))
    here = inside or "ambilight" in (str(n.get("string_id", "")) + str(n.get("context", ""))).lower()
    p = path + [name]
    if here and "node_id" in n:
        out[n["node_id"]] = {"path": " / ".join(p), "type": n.get("type"), "data": {k: v for k, v in (n.get("data") or {}).items() if k != "nodes"}}
    for c in (n.get("data") or {}).get("nodes") or []:
        walk(c, p, out, here)


def values(op, ids):
    res = {}
    for i in range(0, len(ids), 20):
        r = call(op, "menuitems/settings/current", {"nodes": [{"nodeid": x} for x in ids[i:i + 20]]})
        for v in r.get("values", []):
            v = v.get("value", v)
            res[v.get("Nodeid", v.get("nodeid"))] = v.get("data")
        time.sleep(0.3)
    return res


def save(name, obj):
    p = os.path.join(OUT, name)
    json.dump(obj, open(p, "w"), indent=1, ensure_ascii=False)
    uid = os.environ.get("SUDO_UID")
    if uid:
        os.chown(p, int(uid), int(os.environ.get("SUDO_GID", uid)))


# Found in structure.json (2026-11-23, 65OLED707): the nodes worth watching.
WATCH = {
    2130968780: "Ambilight / advanced / brightness (0..10)",
    2130968782: "Ambilight / advanced / saturation (-2..2)",
    2130968639: "Ambilight / advanced / bottom side (list)",
    2130968640: "Ambilight / advanced / bottom side brightness (0..10)",
    2130968636: "Ambilight+hue / follow Ambilight (0..10)",
    2130968843: "Ambilight / advanced / warm white tuning",
    2130968788: "Ambilight / style / follow video (list)",
    2130968778: "Ambilight / advanced / wall colour",
}


def main():
    os.makedirs(OUT, exist_ok=True)
    if os.environ.get("SUDO_UID"):
        os.chown(OUT, int(os.environ["SUDO_UID"]), int(os.environ.get("SUDO_GID", os.environ["SUDO_UID"])))
    op = opener()
    if not os.path.exists(os.path.join(OUT, "structure.json")):
        save("structure.json", call(op, "menuitems/settings/structure"))
    ids = list(WATCH)
    before = values(op, ids)
    save("values_before.json", before)
    for i in ids:
        print("  %-12s %-52s %s" % (i, WATCH[i], json.dumps(before.get(i))[:160]))
    input("\nNow change the setting on the TV (brightness, wall colour...), then press Enter here... ")
    after = values(op, ids)
    save("values_after.json", after)
    ch = [i for i in ids if before.get(i) != after.get(i)]
    print("\nChanged: %d" % len(ch))
    for i in ch:
        print("  %-12s %s\n      %s -> %s" % (i, WATCH[i], json.dumps(before.get(i)), json.dumps(after.get(i))))
    print("\nSaved in results/jointspace_probe/ (no credentials in it). You can set the brightness back now.")


if __name__ == "__main__":
    try:
        main()
    except Exception as e:  # noqa: BLE001
        sys.exit("probe failed: %s" % e)
