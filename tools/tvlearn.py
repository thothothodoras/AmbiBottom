#!/usr/bin/env python3
"""tvlearn.py (2026-11-28) - «Hue -> internal»: how does the TV's Hue stream differ from its own (internal) Ambilight
values for the SAME part of the picture? Lamp 1 (angle 2, left side low) and lamp 5 (angle 8, right side low) read the
same region as the bottom zone of the left / right side in JointSpace /ambilight/processed. The ESP already puts both
into every row of its Hue capture (same clock): lamp values (x16, y16, bri16) and the JointSpace corner sample it holds
(left[0] r,g,b and right[last] r,g,b). So: record normal TV for 20-30 min, then fit the difference.

  record --esp IP [--minutes 30] [--note "..."]    -> results/tvlearn/<UTC>/recording.jsonl.gz (+ analysis)
  analyze DIR                                       -> report.txt + analysis.json
  selftest                                          the analysis on synthetic data with a KNOWN difference

Needs: 5 lamps (angles 2,1,0,9,8), the TV streaming Hue, JointSpace configured on the ESP (switched on for the
recording if it was off, and back off at the end). Changes nothing on the TV. Any content works; a mix (series +
news: colours, dark scenes, cuts, static graphics) teaches the most.
What it reports: the lag between the two paths, the brightness relation (the TV's Hue bri vs the internal level),
a colour matrix internal ≈ A · hue (with its error before / after), black behaviour (the TV's fixed «black» Hue value
vs internal 0), and drift on static pictures. Data paths only - not the light on the wall.
"""
import argparse
import gzip
import json
import math
import random
import sys
import time
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capbin  # noqa: E402 - v0.65: the packed capture pages

HERE = Path(__file__).resolve().parent
RESULTS = HERE.parent / "results" / "tvlearn"
REARM_S = float(__import__("os").environ.get("TVLEARN_REARM_S", "540"))  # the ESP stops its capture by itself after 600 s
MIN_JS_FOR_COLOUR = 12   # internal max below this: too few levels for a colour
COL_V, COL_JS = 4, 29    # row layout: seq, t_ms, cs, n, v[15], out[9], ma, js[6]


# ---------------------------------------------------------------- colour (same as the ESP: color_pipeline.cpp)
def xy_bri_to_srgb(x, y, bri01):
    if y <= 0.0:
        return (0.0, 0.0, 0.0)
    Y = max(0.0, min(1.0, bri01))
    X = (Y / y) * x
    Z = (Y / y) * (1.0 - x - y)
    r = X * 1.656492 - Y * 0.354851 - Z * 0.255038
    g = -X * 0.707196 + Y * 1.655397 + Z * 0.036152
    b = X * 0.051713 - Y * 0.121364 + Z * 1.011530

    def gam(c):
        c = max(0.0, c)
        return 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055
    r, g, b = gam(r), gam(g), gam(b)
    m = max(r, g, b, 1.0)
    return (r / m, g / m, b / m)


def srgb_to_lin(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def hue_lin(x16, y16, bri16):
    """The lamp as the ESP sees it before its own corrections: linear 0..1 per channel."""
    s = xy_bri_to_srgb(x16 / 65535.0, y16 / 65535.0, bri16 / 65535.0)
    return tuple(srgb_to_lin(c) for c in s)


def is_floor(x16, y16, bri16):  # the TV's fixed «black» Hue value (firmware is_tv_black_floor)
    return 0 < bri16 <= 6554 and abs(x16 - 20176) <= 330 and abs(y16 - 21194) <= 330


# ---------------------------------------------------------------- record
def http(url, body=None, timeout=5):
    req = urllib.request.Request(url, data=body.encode() if body is not None else None,
                                 method="POST" if body is not None else "GET",
                                 headers={"Content-Type": "text/plain"} if body is not None else {})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode())


def record(esp, minutes, note):
    base = f"http://{esp}/ambi/api"
    st = http(base + "/state")
    hue = st.get("sources", {}).get("hue", {}).get("status")
    lamps = len(st.get("bottom") or [])
    if hue != "live":
        print("warning: the Hue stream is not live now (TV off / Ambilight+hue off?) - recording anyway")
    if lamps and lamps != 5:
        sys.exit(f"the TV streams {lamps} lamps: this needs 5 (angles 2,1,0,9,8)")
    js = http(base + "/settings/jointspace")
    js_was_on = bool(js.get("enabled"))
    if not js_was_on:
        print("JointSpace is off: switching it on for the recording")
        http(base + "/settings/jointspace", '{"enabled":true}')
    diag0 = http(base + "/diag")
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = RESULTS / stamp
    out.mkdir(parents=True, exist_ok=True)
    meta = {"esp": diag0.get("version"), "started_utc": stamp, "note": note, "minutes": minutes,
            "bad_resets_start": diag0.get("bad_resets")}
    rec = gzip.open(out / "recording.jsonl.gz", "wt")
    rec.write(json.dumps({"meta": meta}) + "\n")

    def arm():
        try:
            http(base + "/capture", '{"on":false}')
        except Exception:  # noqa: BLE001
            pass
        c = http(base + "/capture", '{"on":true}')
        return c.get("next", 0)

    seg, nxt = 0, arm()
    t0 = time.monotonic()
    armed_at, last_print, rows_total, js_ok, last_fetch = t0, t0, 0, 0, 0.0
    print(f"recording {minutes:g} min -> {out} (Ctrl+C stops early; nothing changes on the TV)")
    try:
        while time.monotonic() - t0 < minutes * 60:
            now = time.monotonic()
            if now - armed_at >= REARM_S:  # re-arm before the ESP stops it; the ms clock starts again: a new segment
                seg += 1
                nxt = arm()
                armed_at = now
            if now - last_fetch >= 1.4:  # 2026-11-28: lighter (heap_min fell to 6 KB at 1.0 s + /diag each minute)
                last_fetch = now
                for _ in range(8):
                    try:
                        c = capbin.page(base, nxt, timeout=4)
                    except Exception:  # noqa: BLE001 - 503 busy: next second
                        break
                    rows = c.get("rows") or []
                    if rows:
                        rec.write(json.dumps({"seg": seg, "t": round(now - t0, 3), "cap": rows}) + "\n")
                        rows_total += len(rows)
                        js_ok += sum(1 for r in rows if len(r) > COL_JS and r[COL_JS] >= 0)
                    nxt = c.get("next", nxt)
                    if not c.get("more"):
                        break
                    time.sleep(capbin.PAGE_GAP_S)
            if now - last_print >= (60 if now - t0 < 90 else 300):  # /diag: at 1 min, then every 5 min
                last_print = now
                try:
                    d = http(base + "/diag")
                    extra = f" · ESP free {d.get('heap_free')} B, min {d.get('heap_min')}, bad_resets {d.get('bad_resets')}"
                except Exception:  # noqa: BLE001
                    extra = ""
                print(f"  {int((now - t0) / 60)} min: {rows_total} frames, JointSpace in {100 * js_ok / max(1, rows_total):.0f} %{extra}")
            time.sleep(0.2)
    except KeyboardInterrupt:
        print("stopped")
    finally:
        rec.close()
        try:
            http(base + "/capture", '{"on":false}')
        except Exception:  # noqa: BLE001
            pass
        if not js_was_on:
            try:
                http(base + "/settings/jointspace", '{"enabled":false}')
                print("JointSpace switched off again")
            except Exception:  # noqa: BLE001
                print("could not switch JointSpace off again: do it on the ESP page")
        try:
            d = http(base + "/diag")
            meta_end = {"bad_resets_end": d.get("bad_resets"), "heap_min": d.get("heap_min"), "page_oom": d.get("page_oom")}
            (out / "esp_end.json").write_text(json.dumps(meta_end))
            if d.get("bad_resets") != meta["bad_resets_start"]:
                print(f"!! the ESP restarted with an error during the recording (bad_resets {meta['bad_resets_start']} -> {d.get('bad_resets')})")
        except Exception:  # noqa: BLE001
            pass
    analyze(out)


# ---------------------------------------------------------------- analyze
def load(d):
    meta, segs = None, {}
    with gzip.open(Path(d) / "recording.jsonl.gz", "rt") as f:
        for line in f:
            o = json.loads(line)
            if "meta" in o:
                meta = o["meta"]
                continue
            for r in o["cap"]:
                if len(r) <= COL_JS + 5 or r[3] < 5 or r[2] != 1:
                    continue
                segs.setdefault(o["seg"], {})[r[0]] = r  # by seq: no duplicates
    return meta, {k: [v[s] for s in sorted(v)] for k, v in segs.items()}


def solve3(A, b):  # 3x3 linear system, Cramer
    def det(m):
        return (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))
    D = det(A)
    if abs(D) < 1e-12:
        return None
    out = []
    for i in range(3):
        m = [row[:] for row in A]
        for k in range(3):
            m[k][i] = b[k]
        out.append(det(m) / D)
    return out


def fit_matrix(X, Y):
    """Least squares Y ≈ M · X (3x3, no offset). X, Y: lists of 3-tuples."""
    XtX = [[sum(x[i] * x[j] for x in X) for j in range(3)] for i in range(3)]
    M = []
    for c in range(3):
        XtY = [sum(x[i] * y[c] for x, y in zip(X, Y)) for i in range(3)]
        row = solve3(XtX, XtY)
        if row is None:
            return None
        M.append(row)
    return M


def apply(M, x):
    return tuple(sum(M[r][k] * x[k] for k in range(3)) for r in range(3))


def chroma(v):
    s = sum(v)
    return (v[0] / s, v[1] / s) if s > 1e-9 else None


def series(rows, lamp_col, js_col):
    """[(t_s, hue_lin (3), bri01, floor, js (3) or None)] for one side."""
    out = []
    for r in rows:
        x16, y16, b16 = r[COL_V + lamp_col], r[COL_V + lamp_col + 1], r[COL_V + lamp_col + 2]
        j = r[COL_JS + js_col: COL_JS + js_col + 3]
        out.append((r[1] / 1000.0, hue_lin(x16, y16, b16), b16 / 65535.0, is_floor(x16, y16, b16),
                    tuple(j) if j[0] >= 0 else None))
    return out


def best_lag(S, lags=None):
    """The delay of the internal path behind Hue: correlate the internal level with the Hue level `lag` earlier.
    The internal sample is held until the next poll, so its own changes are the real events."""
    lags = lags or [i * 0.04 for i in range(0, 26)]
    hs = [(t, sum(h)) for t, h, _, _, j in S]
    # only the frames where a NEW internal sample arrived: a held sample would look later than it is
    js, prev = [], None
    for t, _, _, _, j in S:
        if j is not None and j != prev:
            js.append((t, sum(j) / 765.0))
        prev = j
    if len(js) < 50:
        return None, None

    def h_at(t):  # last Hue value at or before t
        lo, hi = 0, len(hs) - 1
        if t < hs[0][0]:
            return None
        while lo < hi:
            mid = (lo + hi + 1) // 2
            if hs[mid][0] <= t:
                lo = mid
            else:
                hi = mid - 1
        return hs[lo][1]
    best = (None, -2.0)
    for L in lags:
        pairs = [(h_at(t - L), v) for t, v in js]
        pairs = [(a, b) for a, b in pairs if a is not None]
        if len(pairs) < 50:
            continue
        ma = sum(a for a, _ in pairs) / len(pairs)
        mb = sum(b for _, b in pairs) / len(pairs)
        cov = sum((a - ma) * (b - mb) for a, b in pairs)
        va = sum((a - ma) ** 2 for a, _ in pairs)
        vb = sum((b - mb) ** 2 for _, b in pairs)
        if va <= 0 or vb <= 0:
            continue
        c = cov / math.sqrt(va * vb)
        if c > best[1]:
            best = (L, c)
    return best


def analyze(d, quiet=False):
    d = Path(d)
    meta, segs = load(d)
    lines = [f"tvlearn · {meta.get('started_utc')} · ESP {meta.get('esp')} · {meta.get('note') or ''}"]
    rep = {"meta": meta, "sides": {}}
    total = sum(len(v) for v in segs.values())
    lines.append(f"{total} Hue frames in {len(segs)} segment(s) (~{total / 25 / 60:.1f} min)")
    for side, lamp_col, js_col in (("left", 0, 0), ("right", 12, 3)):
        pairs, lagc, floor_stats = [], [], {"floor_js0": 0, "floor_jsX": 0, "nofloor_js0": 0}
        static_drift = []
        for rows in segs.values():
            S = series(rows, lamp_col, js_col)
            L, c = best_lag(S)
            if L is not None:
                lagc.append((L, c, len(S)))
        lag = None
        if lagc:  # the segments' lags, weighted by length
            lag = sum(L * n for L, _, n in lagc) / sum(n for _, _, n in lagc)
        for rows in segs.values():
            S = series(rows, lamp_col, js_col)
            prev_j = None
            for i, (t, h, b, fl, j) in enumerate(S):
                if j is None:
                    continue
                if fl:
                    floor_stats["floor_js0" if max(j) == 0 else "floor_jsX"] += 1
                elif max(j) == 0:
                    floor_stats["nofloor_js0"] += 1
                if j == prev_j:  # one pair per new internal sample
                    continue
                prev_j = j
                tt = t - (lag or 0.0)  # the Hue value the internal one corresponds to
                k = i
                while k > 0 and S[k][0] > tt:
                    k -= 1
                _, hh, bb, ffl, _ = S[k]
                if not ffl and max(j) > 0:
                    pairs.append((hh, bb, j))
            # static pictures: the internal sample unchanged (±1) for ≥ 20 s -> the Hue bri at the start vs the end
            run_start = None
            for i, (t, h, b, fl, j) in enumerate(S):
                if j is None:
                    run_start = None
                    continue
                if run_start is None or max(abs(a - c) for a, c in zip(j, S[run_start][4])) > 1:
                    if run_start is not None and t - S[run_start][0] >= 20 and S[run_start][2] > 0.02 and max(S[run_start][4]) > 0:
                        static_drift.append(S[i - 1][2] / S[run_start][2])
                    run_start = i
        res = {"pairs": len(pairs), "lag_s": round(lag, 3) if lag is not None else None,
               "lag_corr": [round(c, 3) for _, c, _ in lagc], **floor_stats}
        # the internal values are small (Ambilight brightness 3: ≤ ~25), so rounding dominates dark samples:
        # the colour fit takes only samples with some light
        bright = [p for p in pairs if max(p[2]) >= MIN_JS_FOR_COLOUR]
        res["pairs_for_colour"] = len(bright)
        if len(bright) >= 30:
            # colour only: both sides scaled to unit sum (the brightness relation is not linear: bri ≈ sqrt(max))
            def unit(v):
                s_ = sum(v)
                return tuple(c / s_ for c in v) if s_ > 1e-9 else None
            XY = [(unit(h), unit(j)) for h, _, j in bright]
            XY = [(a, b) for a, b in XY if a and b]
            X = [a for a, _ in XY]
            Y = [b for _, b in XY]
            M = fit_matrix(X, Y)
            if M:
                def err(f):
                    e = [math.dist(chroma(f(x)) or (0, 0), chroma(y) or (0, 0)) for x, y in zip(X, Y) if chroma(y) and chroma(f(x))]
                    return sorted(e)[len(e) // 2] if e else None
                # brightness: the internal max vs the Hue bri (the 2026-10 finding: bri ≈ sqrt(max / 255))
                br = [(b_, max(j) / 255.0) for _, b_, j in bright]
                sq = [abs(b - math.sqrt(m)) for b, m in br]
                res.update({"matrix": [[round(v, 4) for v in r] for r in M],
                            "chroma_err_median_before": round(err(lambda x: x), 4),
                            "chroma_err_median_after": round(err(lambda x: apply(M, x)), 4),
                            "bri_vs_sqrt_internal_median_abs": round(sorted(sq)[len(sq) // 2], 4)})
        if static_drift:
            static_drift.sort()
            res["static_runs"] = len(static_drift)
            res["static_hue_bri_end_over_start_median"] = round(static_drift[len(static_drift) // 2], 3)
        rep["sides"][side] = res
        lines.append(f"\n{side}: lamp {'1' if side == 'left' else '5'} vs JointSpace {side} bottom zone - {res['pairs']} pairs")
        if res.get("lag_s") is not None:
            lines.append(f"  internal sample behind Hue: {res['lag_s']:.2f} s (correlation {res['lag_corr']})")
        if "matrix" in res:
            lines.append(f"  colour: internal ≈ A · hue, A = {res['matrix']}")
            lines.append(f"  chromaticity error (median, xy-like units): as is {res['chroma_err_median_before']} -> with A {res['chroma_err_median_after']}")
            lines.append(f"  brightness: |Hue bri - sqrt(internal max)| median {res['bri_vs_sqrt_internal_median_abs']}")
        lines.append(f"  black: Hue on its «black» while internal 0: {floor_stats['floor_js0']} frames · Hue «black» but internal lit: "
                     f"{floor_stats['floor_jsX']} · internal 0 but Hue not «black»: {floor_stats['nofloor_js0']}")
        if static_drift:
            lines.append(f"  static pictures (internal unchanged ≥ 20 s): {res['static_runs']} runs, Hue bri end / start median {res['static_hue_bri_end_over_start_median']}")
    if len(lines) and not quiet:
        print("\n".join(lines))
    (d / "analysis.json").write_text(json.dumps(rep, indent=1, ensure_ascii=False))
    (d / "report.txt").write_text("\n".join(lines) + "\n")
    return rep


# ---------------------------------------------------------------- selftest
def xy_from_lin(rgb):
    """Inverse of hue_lin for the selftest: a linear lamp colour -> x16, y16 (brightness from bri)."""
    r, g, b = rgb
    # Wide Gamut RGB D65 -> XYZ (the inverse of the matrix above)
    X = r * 0.664511 + g * 0.154324 + b * 0.162028
    Y = r * 0.283881 + g * 0.668433 + b * 0.047685
    Z = r * 0.000088 + g * 0.072310 + b * 0.986039
    s = X + Y + Z
    return (X / s, Y / s) if s > 0 else (0.3127, 0.329)


def selftest():
    import tempfile
    rnd = random.Random(7)
    A_true = [[0.9, 0.1, 0.0], [0.05, 0.8, 0.05], [0.0, 0.1, 1.1]]
    lag_true = 0.24
    d = Path(tempfile.mkdtemp())
    rec = gzip.open(d / "recording.jsonl.gz", "wt")
    rec.write(json.dumps({"meta": {"started_utc": "selftest", "esp": "selftest"}}) + "\n")
    t, seq, scene_end, col, bri, rows = 0.0, 0, 0.0, (0.5, 0.5, 0.5), 0.3, []
    hist = []  # (t, hue_lin, bri)
    js_next, js_val = 0.0, None
    while t < 300:
        if t >= scene_end:  # a new scene: a random colour and level, sometimes black
            scene_end = t + rnd.uniform(0.5, 6.0)
            if rnd.random() < 0.15:
                col, bri = None, 0.0
            else:
                col = (rnd.random(), rnd.random(), rnd.random())
                bri = rnd.uniform(0.1, 0.45)
        if col is None:
            x16, y16, b16 = 20176, 21194, 4112  # the TV's «black»
        else:
            x, y = xy_from_lin(col)
            x16, y16, b16 = int(x * 65535), int(y * 65535), int(bri * 65535)
        h = hue_lin(x16, y16, b16)
        hist.append((t, h, b16, is_floor(x16, y16, b16)))
        if t >= js_next:  # the internal path: A · (the Hue colour lag_true earlier), polled ~4 / s
            past = [p for p in hist if p[0] <= t - lag_true]
            if past:
                _, ph, pb, pfl = past[-1]
                if pfl:
                    js_val = (0, 0, 0)
                else:
                    v = apply(A_true, ph)
                    lvl = (pb / 65535.0) ** 2 * 255  # bri ≈ sqrt(max / 255)
                    m = max(v) or 1
                    js_val = tuple(max(0, min(255, int(round(c / m * lvl)))) for c in v)
            js_next = t + rnd.uniform(0.2, 0.33)
        seq += 1
        row = [seq, int(t * 1000), 1, 5] + [x16, y16, b16] * 5 + [0] * 9 + [0]
        row += list(js_val) * 2 if js_val is not None else [-1] * 6
        rows.append(row)
        if len(rows) >= 40:
            rec.write(json.dumps({"seg": 0, "t": t, "cap": rows}) + "\n")
            rows = []
        t += 0.04
    rec.write(json.dumps({"seg": 0, "t": t, "cap": rows}) + "\n")
    rec.close()
    rep = analyze(d, quiet=True)
    L = rep["sides"]["left"]
    ok = (L.get("lag_s") is not None and abs(L["lag_s"] - lag_true) <= 0.1 and L.get("pairs", 0) > 50
          and L["chroma_err_median_after"] < L["chroma_err_median_before"]
          and L["chroma_err_median_after"] < 0.03 and L["floor_js0"] > 0)
    print(f"[{'ok' if ok else 'FAIL'}] lag {L.get('lag_s')} (true {lag_true}), {L.get('pairs')} pairs, chroma error "
          f"{L.get('chroma_err_median_before')} -> {L.get('chroma_err_median_after')}, black frames {L.get('floor_js0')}")
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record")
    r.add_argument("--esp", required=True)
    r.add_argument("--minutes", type=float, default=30)
    r.add_argument("--note", default="")
    a = sub.add_parser("analyze")
    a.add_argument("dir")
    sub.add_parser("selftest")
    o = ap.parse_args()
    if o.cmd == "record":
        record(o.esp, o.minutes, o.note)
    elif o.cmd == "analyze":
        analyze(o.dir)
    else:
        sys.exit(selftest())


if __name__ == "__main__":
    main()
