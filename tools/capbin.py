"""capbin.py (v0.65) - read one page of the ESP's Hue capture, packed (GET /capture?fmt=bin, ~47 B a row) when
the firmware has it, the JSON page otherwise. Returns the JSON shape the tools already use:
{"on", "next", "more", "lost", "rows": [[seq, t_ms, cs, n, v[15], out[9], ma, js[6]], ...]}; out / ma are not
sent packed and come back as -1, js as -1 when there was no JointSpace sample.
Between pages the caller waits PAGE_GAP_S, so the ESP's Wi-Fi does not queue several replies at once
(2026-11-29: heap_min 6 KB during recordings = the Wi-Fi driver's TX buffers)."""
import json
import struct
import urllib.request

PAGE_GAP_S = 0.15
_HEAD = struct.Struct("<2sBBBIIH")
_ROW = struct.Struct("<IIBB15HB6B")


def decode(raw):
    magic, ver, on, more, nxt, lost, count = _HEAD.unpack_from(raw, 0)
    if magic != b"AC" or ver != 1:
        raise ValueError("not a packed capture page")
    rows, off = [], _HEAD.size
    for _ in range(count):
        f = _ROW.unpack_from(raw, off)
        off += _ROW.size
        seq, t_ms, cs, n = f[0:4]
        v = list(f[4:19])
        js_ok = f[19]
        js = list(f[20:26]) if js_ok else [-1] * 6
        rows.append([seq, t_ms, cs, n] + v + [-1] * 9 + [-1] + js)
    return {"on": bool(on), "next": nxt, "more": bool(more), "lost": lost, "rows": rows}


def page(base, nxt, timeout=4):
    """base = http://ESP/ambi/api"""
    with urllib.request.urlopen(f"{base}/capture?from={nxt}&fmt=bin", timeout=timeout) as r:
        raw = r.read()
        ctype = r.headers.get("Content-Type", "")
    if "octet-stream" in ctype:
        return decode(raw)
    return json.loads(raw.decode())  # older firmware: it ignores fmt and answers JSON
