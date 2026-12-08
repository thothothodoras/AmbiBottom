#!/bin/bash
# v0.51: fine-tune the white balance by eye - POST /ambi/api/settings/strip {"preview":true,...}
# (only wb_r/g/b + brightness, applied at once, NOT saved), GET reports "preview" + "saved", a normal
# POST ends a preview from the saved values, the floor 0.1, and the page's slider panel (also driven
# in headless Chromium when it is there) - against the simulator (build/esp_app_sim). Loopback only.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18503; SPORT=21913; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$1" $S; }
get() { curl -s $S | js "$1"; }
NVS="$D/state/strip.nvs"

# ---- preview API
curl -s -XPOST -d '{"wb_r":1,"wb_g":0.33,"wb_b":0.23,"brightness":0.65}' $S > /dev/null
check "a normal POST saves (strip.nvs), no preview" "[ -f $NVS ] && grep -q '\"wb_g\":0.33' $NVS && [ \"\$(get 'd[\"preview\"]')\" = False ]"
cp "$NVS" "$D/before.nvs"
check "preview: 200 and the values in force at once" "[ \$(code '{\"preview\":true,\"wb_r\":1,\"wb_g\":0.4,\"wb_b\":0.2,\"brightness\":0.8}') = 200 ] && [ \"\$(get 'd[\"settings\"][\"wb_g\"],d[\"settings\"][\"wb_b\"],d[\"settings\"][\"brightness\"]')\" = '0.4 0.2 0.8' ]"
check "preview: NOT saved (strip.nvs unchanged)" "cmp -s $NVS $D/before.nvs"
check "GET: preview true + what is saved" "[ \"\$(get 'd[\"preview\"],d[\"saved\"][\"wb_g\"],d[\"saved\"][\"brightness\"]')\" = 'True 0.33 0.65' ]"
curl -s -XPOST -d '{"preview":true,"wb_g":0.45}' $S > /dev/null
check "a second preview keeps the first saved values" "[ \"\$(get 'd[\"saved\"][\"wb_g\"],d[\"settings\"][\"wb_g\"]')\" = '0.33 0.45' ]"
check "preview refused for any other key (422 preview_wb_only), or a non-number" "[ \$(code '{\"preview\":true,\"led_count\":10}') = 422 ] && [ \$(code '{\"preview\":true,\"wb_g\":\"x\"}') = 422 ] && curl -s -XPOST -d '{\"preview\":true,\"rise_ms\":1}' $S | grep -q preview_wb_only"
curl -s -XPOST -d '{"rise_ms":200}' $S > /dev/null
check "another normal change ends the preview from the SAVED wb / brightness (a preview is never saved by it)" "[ \"\$(get 'd[\"preview\"],d[\"settings\"][\"wb_g\"],d[\"settings\"][\"brightness\"],d[\"settings\"][\"rise_ms\"]')\" = 'False 0.33 0.65 200' ] && grep -q '\"wb_g\":0.33' $NVS"
curl -s -XPOST -d '{"preview":true,"wb_g":0.5,"brightness":0.7}' $S > /dev/null
curl -s -XPOST -d '{"wb_r":1,"wb_g":0.5,"wb_b":0.23,"brightness":0.7}' $S > /dev/null
check "Save = a normal POST with the four values: saved, preview over" "[ \"\$(get 'd[\"preview\"],d[\"settings\"][\"wb_g\"]')\" = 'False 0.5' ] && grep -q '\"wb_g\":0.5' $NVS && grep -q '\"brightness\":0.7' $NVS"
curl -s -XPOST -d '{"preview":true,"wb_b":0.05}' $S > /dev/null
check "floor 0.1 (was 0.2), also in a preview" "[ \"\$(get 'd[\"settings\"][\"wb_b\"]')\" = 0.1 ]"
curl -s -XPOST -d '{"preview":true,"wb_g":0.9}' $S > /dev/null
kill $SIMPID; wait $SIMPID 2>/dev/null
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "a restart drops an unsaved preview (back to the saved 0.5, no preview)" "[ \"\$(get 'd[\"preview\"],d[\"settings\"][\"wb_g\"]')\" = 'False 0.5' ]"

# ---- page
P="$D/en.html"; curl -s $H/ambi/en > "$P"
# v0.55: the eye panel became «Strip colour» - warm / tint / saturation / brightness act as trim_warm / trim_green /
# saturation / brightness on the ESP (on top of the matrix or the white balance); the R / G / B sliders are gone
check "page: «Strip colour» panel (warm / tint / saturation / brightness, Save / Cancel / reset), no R / G / B sliders" "for id in eyeWarm eyeTint eyeSat eyeBri eyeSave eyeCancel colReset eyeVal; do grep -q \"id=\\\"\$id\\\"\" $P || false; done && ! grep -q 'id=\"eyeR\"' $P"
check "page: sliders send preview:true with the four values" "grep -q \"Object.assign({preview:true},eyeVals())\" $P"
check "page (English): the panel is translated" "grep -q '>Strip colour<' $P && grep -q '>Warm<' $P && grep -q '>Magenta<' $P"

# ---- headless Chromium (optional): move the warm slider, the sim sees a preview, Cancel undoes it
CHROME=${CHROME:-$HOME/.cache/ms-playwright/chromium-1252/chrome-linux64/chrome}
NODE_PATH=${NODE_PATH:-$HOME/.npm/_npx/e41f203b7505f1fb/node_modules}
if [ -x "$CHROME" ] && [ -d "$NODE_PATH/playwright" ]; then
cat > "$D/eye.js" <<EOF
const {chromium}=require('playwright');
(async()=>{const b=await chromium.launch({executablePath:'$CHROME'});const p=await b.newPage();const errs=[];
p.on('pageerror',e=>errs.push(String(e)));
await p.goto('$H/ambi/en',{waitUntil:'load'});await p.waitForTimeout(3500);
const g=async()=>(await (await fetch('$S')).json());
const s0=await g();
await p.evaluate(()=>{const e=document.getElementById('eyeWarm');e.value='-60';e.dispatchEvent(new Event('input'));});
await p.waitForTimeout(900);const s1=await g();
const saveOn=await p.evaluate(()=>!document.getElementById('eyeSave').disabled);
await p.evaluate(()=>document.getElementById('eyeCancel').click());await p.waitForTimeout(900);const s2=await g();
console.log(JSON.stringify({errs,s0:s0.settings,s1:{p:s1.preview,...s1.settings},saveOn,s2:{p:s2.preview,...s2.settings}}));
await b.close();})().catch(e=>{console.log(JSON.stringify({fatal:String(e)}));process.exit(1);});
EOF
NODE_PATH="$NODE_PATH" node "$D/eye.js" > "$D/eye.json" 2>&1
pyc() { python3 -c "import json,sys;d=json.load(open('$D/eye.json'));sys.exit(0 if ($1) else 1)" 2>/dev/null; }
check "browser: no JS errors" "pyc 'not d.get(\"fatal\") and d[\"errs\"]==[]' || { cat $D/eye.json; false; }"
check "browser: warm slider = preview with trim_warm -0.6 (the white balance untouched), Save enabled" "pyc 'd[\"s1\"][\"p\"] and d[\"s1\"][\"trim_warm\"]==-0.6 and d[\"s1\"][\"wb_b\"]==d[\"s0\"][\"wb_b\"] and d[\"saveOn\"]'"
check "browser: Cancel = back to the saved values, preview over" "pyc 'not d[\"s2\"][\"p\"] and d[\"s2\"][\"trim_warm\"]==d[\"s0\"][\"trim_warm\"]'"
else echo "[skip] headless Chromium (no $CHROME or playwright)"; fi

kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
