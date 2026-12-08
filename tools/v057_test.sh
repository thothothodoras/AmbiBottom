#!/bin/bash
# v0.57: the «Πλαϊνά από την TV» switch follows the ESP (not only its first read) and retries busy replies; the page
# asks half as often while JointSpace is live; the JointSpace memory numbers in /diag - against the simulator.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18507; SPORT=21917; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
P="$R/firmware/wled-usermod/AmbiBottom/ambi_page_el.html"
U="$R/firmware/wled-usermod/AmbiBottom/usermod_ambibottom.h"
A="$R/firmware/wled-usermod/lib/AmbiBottomEsp/src/ambi_bottom_app.cpp"
check "firmware: the JointSpace switch is never turned away by the low-memory floor" "grep -q 'sub != F(\"/settings/jointspace\")' $U"
check "firmware: JointSpace closes below 30 KB free or without a 12 KB block; its cost in /diag" "grep -q 'kJsDropFree = 30000' $A && grep -q 'b < kJsDropBlock' $A && grep -q '\"js_cost\"' $A && curl -s $H/ambi/api/diag | grep -q js_cost"
check "page: polling at half rate while JointSpace is live, the usage log every 15 s" "grep -q 'window.ambiSlowPoll&&(pollN++%2)' $P && grep -q 'loadLog();},15000)' $P"
check "page: both switches follow the state every second, a change retries 503" "grep -q \"const on=j.status!=='off'\" $P && grep -q 'if(r.status!==503)break' $P && grep -q 'window.ambiJsSet(\$(.jsOn.).checked)' $P"

CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ -x "$CHROME" ] && [ -d "$NODE_PATH/playwright" ]; then
cat > "$D/sw.js" <<EOF
const {chromium}=require('playwright');
(async()=>{const b=await chromium.launch({executablePath:'$CHROME'});const p=await b.newPage();const errs=[];let n503=0,posts=0;
p.on('pageerror',e=>errs.push(String(e)));
// the first two switch POSTs get «busy» (as the ESP did with JointSpace on), the third goes through
await p.route('**/ambi/api/settings/jointspace',async r=>{if(r.request().method()==='POST'){posts++;if(n503<2){n503++;return r.fulfill({status:503,contentType:'application/json',body:'{"error":"busy_low_memory"}'});}}r.continue();});
await p.goto('$H/ambi/el',{waitUntil:'load'});await p.waitForTimeout(3500);
const s0=await p.evaluate(()=>document.getElementById('jsLive').checked);
// switched off elsewhere (curl): the page follows by itself
await fetch('$H/ambi/api/settings/jointspace',{method:'POST',body:JSON.stringify({enabled:false})});
await p.waitForTimeout(2500);const s1=await p.evaluate(()=>document.getElementById('jsLive').checked);
// switched on from the page: two busy replies, then it goes through
await p.evaluate(()=>{const e=document.getElementById('jsLive');e.checked=true;e.dispatchEvent(new Event('change'));});
await p.waitForTimeout(5500);
const en=(await (await fetch('$H/ambi/api/settings/jointspace')).json()).enabled;
const s2=await p.evaluate(()=>document.getElementById('jsLive').checked);
console.log(JSON.stringify({errs,s0,s1,s2,en,posts}));await b.close();})().catch(e=>{console.log(JSON.stringify({fatal:String(e)}));process.exit(1);});
EOF
NODE_PATH="$NODE_PATH" node "$D/sw.js" > "$D/sw.json" 2>&1
pyc() { python3 -c "import json,sys;d=json.load(open('$D/sw.json'));sys.exit(0 if ($1) else 1)" 2>/dev/null; }
check "browser: no JS errors" "pyc 'not d.get(\"fatal\") and d[\"errs\"]==[]' || { cat $D/sw.json; false; }"
check "browser: switched off elsewhere -> the switch follows within 2.5 s" "pyc 'd[\"s0\"]==True and d[\"s1\"]==False'"
check "browser: on from the page through two busy replies (3 POSTs), the ESP has it, the switch stays on" "pyc 'd[\"en\"]==True and d[\"s2\"]==True and d[\"posts\"]==3'"
else echo "[skip] headless Chromium (no $CHROME or playwright)"; fi

kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
