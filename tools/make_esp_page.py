#!/usr/bin/env python3
"""The AmbiBottom ESP page (/ambi) from its own source.

v0.75: the ESP page has its OWN source, firmware/wled-usermod/AmbiBottom/page/ambi_page.src.html (Greek,
with comments). Edit that file. The Linux bridge page (src/monitor_server.cpp) is frozen legacy and no
longer feeds the ESP page (the old patch-based generator is kept in tools/legacy/ for reference).

This script makes, next to the usermod:
  ambi_page.html          English page (the default, /ambi and /ambi/en)
  ambi_page_el.html       Greek page as the browser ends up with it (reference, tests)
  ambi_page_el_patch.json Greek = a token patch on the English page (/ambi/el.json)
  ambi_page_el_loader.html the tiny /ambi/el loader
  ambi_page_gz.h          the gzipped English page + Greek patch for the firmware

English = every Greek text run replaced from tools/i18n/el_to_en.json (a run without a translation stops
the build, so nothing Greek slips into the English page). Greek inside code comments is not allowed for
the same reason: write comments in English.

usage: tools/make_esp_page.py [--check]   (--check: exit 1 if the files are not up to date)
"""
import gzip
import json
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(REPO, "firmware", "wled-usermod", "AmbiBottom")
SRC = os.path.join(OUT_DIR, "page", "ambi_page.src.html")
OUT_HTML = os.path.join(OUT_DIR, "ambi_page.html")
OUT_HTML_EL = os.path.join(OUT_DIR, "ambi_page_el.html")
OUT_EL_PATCH = os.path.join(OUT_DIR, "ambi_page_el_patch.json")
OUT_EL_LOADER = os.path.join(OUT_DIR, "ambi_page_el_loader.html")
OUT_H = os.path.join(OUT_DIR, "ambi_page_gz.h")
I18N = os.path.join(REPO, "tools", "i18n", "el_to_en.json")

# v0.49 (space): Greek is no longer a second full page (66 KB gz) but a patch on the English one
# (~22 KB gz). Both pages are split at the same delimiters (< > ' " `, the GREEK_RUN boundaries, so the
# token lists line up 1:1); the patch lists the tokens that differ. /ambi/el serves a tiny loader that
# fetches /ambi/en and /ambi/el.json, swaps the tokens and writes the page. The build proves that
# English + patch == the Greek page, byte for byte.
TOKEN_SPLIT = re.compile(r"""([<>'"`])""")
EL_LOADER = """<!doctype html><html lang="el"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>AmbiBottom</title><style>body{margin:0;background:#0a0e17;color:#8998b3;font:14px sans-serif;padding:30px}</style></head><body>Φόρτωση…<script>
(async()=>{try{const[h,pt]=await Promise.all([fetch('/ambi/en',{cache:'no-store'}).then(r=>r.text()),fetch('/ambi/el.json',{cache:'no-store'}).then(r=>r.json())]);
const t=h.split(/([<>'"`])/);if(t.length!==pt.n)throw new Error('size');for(const[i,x]of pt.p)t[i]=x;
document.open();document.write(t.join(''));document.close();}catch(e){location.replace('/ambi/en');}})();
</script></body></html>
"""


def squeeze(page):
    out = []
    for line in page.split("\n"):
        t = line.strip()
        if not t or t.startswith("//") or (t.startswith("/*") and t.endswith("*/") and t.count("*/") == 1):
            continue
        out.append(t)
    return "\n".join(out)


def el_patch(en, el):
    te, tl = TOKEN_SPLIT.split(en), TOKEN_SPLIT.split(el)
    if len(te) != len(tl):
        sys.exit(f"Greek patch: token counts differ ({len(te)} / {len(tl)})")
    patch = [[i, b] for i, (a, b) in enumerate(zip(te, tl)) if a != b]
    t = list(te)
    for i, x in patch:
        t[i] = x
    if "".join(t) != el:
        sys.exit("Greek patch: English + patch != the Greek page")
    return json.dumps({"n": len(te), "p": patch}, ensure_ascii=False, separators=(",", ":"))


GREEK_RUN = re.compile(r"[^<>'\"`]*[\u0370-\u03FF\u1F00-\u1FFF][^<>'\"`]*")


def to_english(page):
    """v0.45: the English page = the Greek page with every Greek text run replaced from
    tools/i18n/el_to_en.json (keys = the runs, stripped). A run without a translation stops the
    build with the list, so nothing Greek slips into the English page."""
    with open(I18N, encoding="utf-8") as f:
        tr = json.load(f)
    missing = []

    def one(m):
        t = m.group(0)
        k = t.strip()
        if k not in tr:
            missing.append(k)
            return t
        lead = t[:len(t) - len(t.lstrip())]
        trail = t[len(t.rstrip()):]
        return lead + tr[k] + trail

    out = GREEK_RUN.sub(one, page)
    if missing:
        sys.exit("no English for these texts (add them to tools/i18n/el_to_en.json):\n" +
                 "\n".join(json.dumps(k, ensure_ascii=False) for k in sorted(set(missing))))
    out = out.replace('<html lang="el">', '<html lang="en">', 1)
    a = """<a class="pill lang-link" href="/ambi/en" hreflang="en" title="English" onclick="try{localStorage.setItem('ambiLang','en')}catch(e){}">EN</a>"""
    if out.count(a) != 1:
        sys.exit("language link not found")
    out = out.replace(a, a.replace("/ambi/en", "/ambi/el").replace('"en"', '"el"').replace("'en'", "'el'")
                         .replace('title="English"', 'title="Ελληνικά"').replace(">EN</a>", ">ΕΛ</a>"), 1)
    return out


def header(pages):
    lines = ["// Generated by tools/make_esp_page.py from page/ambi_page.src.html - do not edit.",
             "// The AmbiBottom page (/ambi), gzipped: English (AMBI_PAGE_GZ); Greek = a patch on it (AMBI_PAGE_EL_PATCH_GZ)",
             "// applied in the browser by AMBI_PAGE_EL_LOADER (v0.49).",
             "#pragma once", "#include <Arduino.h>", "",
             "// v0.48: AMBIBOTTOM_PAGE_EL=0 (e.g. the 4 MB ESP32 build) leaves Greek out (v0.49: the ~22 KB patch)",
             "#ifndef AMBIBOTTOM_PAGE_EL", "#define AMBIBOTTOM_PAGE_EL 1", "#endif", ""]
    for name, gz, html_len in pages:
        if name == "AMBI_PAGE_EL_PATCH_GZ":
            lines.append("#if AMBIBOTTOM_PAGE_EL")
        lines += [f"// {len(gz)} bytes gzipped, {html_len} bytes as HTML",
                  f"static const size_t {name}_LEN = {len(gz)};",
                  f"static const uint8_t {name}[] PROGMEM = {{"]
        for i in range(0, len(gz), 20):
            lines.append("  " + ",".join(str(b) for b in gz[i:i + 20]) + ",")
        lines += ["};"]
        if name == "AMBI_PAGE_EL_PATCH_GZ":
            lines.append("static const char AMBI_PAGE_EL_LOADER[] PROGMEM = R\"AMBI(" + EL_LOADER + ")AMBI\";")
            lines.append("#endif")
        lines.append("")
    return "\n".join(lines)


def main():
    check = "--check" in sys.argv[1:]
    with open(SRC, encoding="utf-8") as f:
        el = f.read()
    en = to_english(el)
    # v0.65: squeezed AFTER the translation (the i18n keys are exact texts, indentation included), the same way on
    # both pages, so the token lists still line up: no leading spaces, no blank lines, no whole-line // or /* */
    # comments (version notes the browser never needs). ~5 KB gz on the English page.
    el, en = squeeze(el), squeeze(en)
    patch = el_patch(en, el)
    pages, outs = [], [(OUT_HTML_EL, el), (OUT_EL_PATCH, patch), (OUT_EL_LOADER, EL_LOADER)]
    for name, txt, fn in (("AMBI_PAGE_GZ", en, OUT_HTML), ("AMBI_PAGE_EL_PATCH_GZ", patch, None)):
        data = txt.encode("utf-8")
        pages.append((name, gzip.compress(data, compresslevel=9, mtime=0), len(data)))
        if fn:
            outs.append((fn, txt))
    outs.append((OUT_H, header(pages)))
    if check:
        ok = all(os.path.exists(fn) and open(fn, encoding="utf-8").read() == txt for fn, txt in outs)
        print("ESP page up to date" if ok else "ESP page OUT OF DATE: run tools/make_esp_page.py")
        sys.exit(0 if ok else 1)
    for fn, txt in outs:
        with open(fn, "w", encoding="utf-8") as f:
            f.write(txt)
    print("wrote " + ", ".join(f"{n} {len(g)} B gz ({l} B)" for n, g, l in pages))


if __name__ == "__main__":
    main()
