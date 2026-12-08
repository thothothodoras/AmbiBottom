#!/bin/bash
# v0.77: the boot intro delay in tenths of a second (measured 11.5 s on the 65OLED707), default 11.5 s instead of 18.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18579; SPORT=21979; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
U_H=$R/firmware/wled-usermod/AmbiBottom/usermod_ambibottom.h
SRC=$R/firmware/wled-usermod/AmbiBottom/page/ambi_page.src.html
check "page files up to date" "python3 $T/make_esp_page.py --check > /dev/null"
check "page budget: < 70000 B gz" "[ \$(grep -o 'AMBI_PAGE_GZ_LEN = [0-9]*\|AMBI_PAGE_GZ_LEN [0-9]*' $R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h | grep -o '[0-9]*\$') -lt 70000 ]"
check "usermod: version v0.77-beta or later" "grep -qE '#define AMBIBOTTOM_VERSION \"v0\.(7[7-9]|[89][0-9])' $U_H"
check "usermod: delay kept in tenths, default 115 (11.5 s)" "grep -q 'uint16_t introDelayDs = 115;' $U_H && grep -q 'introDelayDs / 10.0 - millis() / 1000.0' $U_H"
check "usermod: API takes a number with tenths (not only integers), 0-40" "grep -q 'd\[\"intro_delay_s\"\].is<float>()' $U_H && grep -q 'lround(v \* 10.0)' $U_H"
check "usermod: WLED config keeps the key introDelayS (seconds, float; a v0.76 config reads the same)" "grep -q 'top\[F(\"introDelayS\")\] = introDelayDs / 10.0f;' $U_H && grep -q 'getJsonValue(top\[F(\"introDelayS\")\], s, 11.5f)' $U_H"
check "page: delay input steps by 0.1, shows the ESP value" "grep -q 'id=\"devIntroDelay\" type=\"number\" min=\"0\" max=\"40\" step=\"0.1\"' $SRC && grep -q \"value=dev.intro_delay_s;\" $SRC"

"$SIM" "$D/s" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMP=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.1; done
dly() { curl -s $H/ambi/api/settings/device | python3 -c 'import json,sys;print(json.load(sys.stdin)["intro_delay_s"])'; }
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$1" $H/ambi/api/settings/device; }
check "default delay 11.5" "[ \"\$(dly)\" = 11.5 ]"
check "POST 11.7 -> 200, reads back 11.7" "[ \"\$(code '{\"intro_delay_s\":11.7}')\" = 200 ] && [ \"\$(dly)\" = 11.7 ]"
check "POST 12 (whole) -> reads back 12 (no .0)" "[ \"\$(code '{\"intro_delay_s\":12}')\" = 200 ] && [ \"\$(dly)\" = 12 ]"
check "POST 11.55 -> rounded to 11.6" "[ \"\$(code '{\"intro_delay_s\":11.55}')\" = 200 ] && [ \"\$(dly)\" = 11.6 ]"
check "POST 40.1 / -0.5 -> 422, value unchanged" "[ \"\$(code '{\"intro_delay_s\":40.1}')\" = 422 ] && [ \"\$(code '{\"intro_delay_s\":-0.5}')\" = 422 ] && [ \"\$(dly)\" = 11.6 ]"
code '{"intro_delay_s":11.5}' > /dev/null

CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ ! -x "$CHROME" ] || [ ! -d "$NODE_PATH/playwright" ]; then
  echo "(no headless Chrome: browser checks skipped)"
else
  cat > "$D/p.js" <<'JS'
const { chromium } = require('playwright');
(async () => {
  const H = process.env.SIM_URL, out = {}, errs = [];
  const b = await chromium.launch({ executablePath: process.env.CHROME });
  const p = await b.newPage({ viewport: { width: 1440, height: 900 } }); p.on('pageerror', e => errs.push(String(e)));
  await p.goto(H + '/ambi/el'); await p.waitForTimeout(2500);
  await p.evaluate(() => window.ambiGoto('espDevPanel')); await p.waitForTimeout(600);
  out.before = await p.$eval('#devIntroDelay', e => e.value);
  await p.fill('#devIntroDelay', '11.3'); out.valid = await p.$eval('#devIntroDelay', e => e.checkValidity());
  let sent = null; p.on('request', r => { if (r.url().endsWith('/settings/device') && r.method() === 'POST') sent = r.postData(); });
  await p.click('#devSave'); await p.waitForTimeout(1500);
  out.sent = sent;
  out.api = await p.evaluate(() => fetch('/ambi/api/settings/device').then(r => r.json()).then(j => j.intro_delay_s));
  await p.reload(); await p.waitForTimeout(2500);
  await p.evaluate(() => window.ambiGoto('espDevPanel')); await p.waitForTimeout(600);
  out.after = await p.$eval('#devIntroDelay', e => e.value);
  out.errs = errs; console.log(JSON.stringify(out)); await b.close();
})();
JS
  CHROME="$CHROME" NODE_PATH="$NODE_PATH" SIM_URL=$H timeout 60 node "$D/p.js" > "$D/out.json" 2> "$D/node.err"
  J() { python3 -c "import json,sys;d=json.load(open('$D/out.json'));sys.exit(0 if ($1) else 1)" 2>/dev/null; }
  cat "$D/out.json"
  check "page: the field shows 11.5, accepts 11.3 (valid with step 0.1)" "J 'd[\"before\"]==\"11.5\" and d[\"valid\"]'"
  check "page: Save sends only intro_delay_s 11.3, the ESP keeps 11.3, the reloaded page shows 11.3" "J 'json.loads(d[\"sent\"])=={\"intro_delay_s\":11.3} and d[\"api\"]==11.3 and d[\"after\"]==\"11.3\"'"
  check "no page errors" "J 'not d[\"errs\"]'"
fi
kill $SIMP 2>/dev/null; wait 2>/dev/null
echo "v0.77: $OK ok, $BAD failed"; [ $BAD -eq 0 ] && rm -rf "$D" || echo "(logs in $D)"
