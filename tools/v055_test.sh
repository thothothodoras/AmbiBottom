#!/bin/bash
# v0.55: one colour place - the eye trim (trim_warm / trim_green) and saturation on the ESP, the slots keep
# the whole colour profile and remember the reference («Επαναφορά στη βαθμονόμηση»), the companion's
# mailbox (remote control from the ESP page) and its result file - against the simulator. Loopback only.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18505; SPORT=21915; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
[ -x "$SIM" ] || { echo "no $SIM (cd build && make esp_app_sim)"; exit 1; }
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
S=$H/ambi/api/settings/strip; W=$H/ambi/api/settings/wb_slots; C=$H/ambi/api/companion
NVS="$D/state/strip.nvs"
code() { curl -s -o /dev/null -w '%{http_code}' -XPOST -d "$2" "$1"; }
get() { curl -s $S | js "$1"; }
slots() { curl -s $W | js "$1"; }

# ---- the trim + saturation settings
check "defaults: trim 0 / 0, saturation 1" "[ \"\$(get 'd[\"settings\"][\"trim_warm\"],d[\"settings\"][\"trim_green\"],d[\"settings\"][\"saturation\"]')\" = '0 0 1' ]"
curl -s -XPOST -d '{"wb_r":1,"wb_g":0.38,"wb_b":0.22,"brightness":0.6}' $S > /dev/null
cp "$NVS" "$D/before.nvs"
check "preview with trim + saturation: 200, in force, not saved" "[ \$(code $S '{\"preview\":true,\"trim_warm\":-0.4,\"trim_green\":0.3,\"saturation\":1.2,\"brightness\":0.5}') = 200 ] && [ \"\$(get 'd[\"preview\"],d[\"settings\"][\"trim_warm\"],d[\"settings\"][\"saturation\"],d[\"settings\"][\"brightness\"]')\" = 'True -0.4 1.2 0.5' ] && cmp -s $NVS $D/before.nvs"
check "GET saved during the preview: the trims as saved (0 / 1)" "[ \"\$(get 'd[\"saved\"][\"trim_warm\"],d[\"saved\"][\"saturation\"]')\" = '0 1' ]"
check "preview: a trim past the end is clamped (2), a string -> 422" "[ \$(code $S '{\"preview\":true,\"trim_warm\":3}') = 200 ] && [ \"\$(get 'd[\"settings\"][\"trim_warm\"]')\" = 2 ] && [ \$(code $S '{\"preview\":true,\"saturation\":\"x\"}') = 422 ]"
curl -s -XPOST -d '{"rise_ms":120}' $S > /dev/null
check "another normal change ends the preview from the SAVED trims" "[ \"\$(get 'd[\"preview\"],d[\"settings\"][\"trim_warm\"],d[\"settings\"][\"saturation\"]')\" = 'False 0 1' ]"
curl -s -XPOST -d '{"trim_warm":-0.25,"trim_green":0.1,"saturation":0.9}' $S > /dev/null
check "a normal POST saves the trims (strip.nvs)" "grep -q '\"trim_warm\":-0.25' $NVS && grep -q '\"saturation\":0.9' $NVS"

# ---- slots: the whole profile + the reference
check "no reference yet: active 0, reset -> 409 no_reference" "[ \"\$(slots 'd[\"active\"]')\" = 0 ] && [ \$(code $W '{\"action\":\"reset\"}') = 409 ]"
curl -s -XPOST -d '{"slot":2,"action":"save","name":"Βαθμονόμηση"}' $W > /dev/null
check "save (what is in force) keeps brightness + trims + saturation, becomes the reference, not modified" "[ \"\$(slots 'd[\"slots\"][1][\"brightness\"],d[\"slots\"][1][\"trim_warm\"],d[\"slots\"][1][\"saturation\"],d[\"active\"],d[\"modified\"]')\" = '0.6 -0.25 0.9 2 False' ]"
curl -s -XPOST -d '{"slot":3,"action":"save","name":"Άλλη","values":{"cm_on":true,"cm":[0.9,0,0,0,0.5,0,0,0,0.4],"brightness":0.8}}' $W > /dev/null
check "save with values (the companion's way) does NOT change the reference" "[ \"\$(slots 'd[\"active\"],d[\"slots\"][2][\"brightness\"],d[\"slots\"][2][\"cm_on\"]')\" = '2 0.8 True' ]"
curl -s -XPOST -d '{"brightness":0.3,"trim_green":0.6}' $S > /dev/null
check "a change after loading -> modified" "[ \"\$(slots 'd[\"modified\"]')\" = True ]"
check "reset: back to the reference exactly (brightness, trims, saturation), not modified" "[ \$(code $W '{\"action\":\"reset\"}') = 200 ] && [ \"\$(get 'd[\"settings\"][\"brightness\"],d[\"settings\"][\"trim_green\"],d[\"settings\"][\"trim_warm\"],d[\"settings\"][\"saturation\"]')\" = '0.6 0.1 -0.25 0.9' ] && [ \"\$(slots 'd[\"modified\"]')\" = False ]"
curl -s -XPOST -d '{"preview":true,"trim_warm":1}' $S > /dev/null
check "a running preview counts as modified" "[ \"\$(slots 'd[\"preview\"],d[\"modified\"]')\" = 'True True' ]"
curl -s -XPOST -d '{"slot":3,"action":"load"}' $W > /dev/null
check "load slot 3: its matrix + brightness, trims of an unset profile = 0 / 1, reference 3" "[ \"\$(get 'd[\"settings\"][\"cm_on\"],d[\"settings\"][\"brightness\"],d[\"preview\"]')\" = 'True 0.8 False' ] && [ \"\$(slots 'd[\"active\"]')\" = 3 ]"
printf '{"name":"Παλιά","wb":[1,0.5,0.4],"keep_pure":true}' > "$D/state/wb_slot1.nvs"
curl -s -XPOST -d '{"brightness":0.45,"trim_warm":0.5}' $S > /dev/null
curl -s -XPOST -d '{"slot":1,"action":"load"}' $W > /dev/null
check "an older slot (v0.53, no profile): trims off, saturation 1, brightness kept; GET shows null" "[ \"\$(get 'd[\"settings\"][\"trim_warm\"],d[\"settings\"][\"saturation\"],d[\"settings\"][\"brightness\"]')\" = '0 1 0.45' ] && [ \"\$(slots 'd[\"slots\"][0][\"trim_warm\"]')\" = None ]"
curl -s -XPOST -d '{"slot":1,"action":"clear"}' $W > /dev/null
check "clearing the reference slot clears the reference" "[ \"\$(slots 'd[\"active\"]')\" = 0 ]"
kill $SIMPID; wait $SIMPID 2>/dev/null
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
curl -s -XPOST -d '{"slot":2,"action":"load"}' $W > /dev/null
kill $SIMPID; wait $SIMPID 2>/dev/null
"$SIM" "$D/state" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
check "the reference survives a restart" "[ \"\$(slots 'd[\"active\"]')\" = 2 ]"

# ---- the companion's mailbox
check "mailbox empty: seq 0, no phone, no result" "[ \"\$(curl -s $C | js 'd[\"seq\"],d[\"phone\"],d[\"result\"]')\" = '0 None None' ]"
check "the ESP page sends «start»: seq 1, cmd start" "[ \"\$(curl -s -XPOST -d '{\"cmd\":\"start\"}' $C | js 'd[\"seq\"],d[\"cmd\"]')\" = '1 start' ]"
python3 -c "print('{\"status\":{\"text\":\"'+'a'*1100+'\"}}')" > "$D/big1.json"
python3 -c "print('{\"a\":\"'+'a'*17000+'\"}')" > "$D/big17.json"
codef() { curl -s -o /dev/null -w '%{http_code}' -XPOST --data-binary @"$2" "$1"; }
check "bad commands: 422 (unknown cmd, status not an object, nothing), 400 (not JSON), 413 (> 1 KB)" "[ \$(code $C '{\"cmd\":\"reboot\"}') = 422 ] && [ \$(code $C '{\"status\":1}') = 422 ] && [ \$(code $C '{}') = 422 ] && [ \$(code $C 'x') = 400 ] && [ \$(codef $C $D/big1.json) = 413 ]"
curl -s -XPOST -d '{"status":{"text":"Φάση B","progress":0.4,"locked":true},"ack":1}' $C > /dev/null
check "the phone acks + reports: ack 1, its status, a fresh age" "[ \"\$(curl -s $C | js 'd[\"ack\"],d[\"phone\"][\"text\"],d[\"phone\"][\"progress\"],d[\"phone_age_s\"]<2')\" = '1 Φάση B 0.4 True' ]"
check "an ack beyond the last command is capped" "[ \"\$(curl -s -XPOST -d '{\"ack\":9}' $C | js 'd[\"ack\"]')\" = 1 ]"

# ---- the result file
check "result: not there yet (404), a non-object refused (422), > 16 KB refused (413)" "[ \$(curl -s -o /dev/null -w '%{http_code}' $H/ambi/api/calib_result) = 404 ] && [ \$(code $H/ambi/api/calib_result '[1]') = 422 ] && [ \$(codef $H/ambi/api/calib_result $D/big17.json) = 413 ]"
check "result: kept and read back as sent; the mailbox shows its size" "[ \$(code $H/ambi/api/calib_result '{\"v\":\"0.18\",\"compare\":[1,2]}') = 200 ] && [ \"\$(curl -s $H/ambi/api/calib_result)\" = '{\"v\":\"0.18\",\"compare\":[1,2]}' ] && [ \"\$(curl -s $C | js 'd[\"result\"][\"size\"]')\" = 28 ]"

# ---- the page
P="$R/firmware/wled-usermod/AmbiBottom/ambi_page_el.html"
check "page: «Χρώμα ταινίας» with the four sliders, reset, status line; the old camera code gone" "grep -q '>Χρώμα ταινίας<' $P && grep -q 'id=\"eyeSat\"' $P && grep -q 'id=\"colReset\"' $P && grep -q 'id=\"colNow\"' $P && ! grep -q 'camCanvas' $P"
check "page: remote control buttons + the mailbox poll; JointSpace switch on the Live tab" "grep -q 'id=\"remStart\"' $P && grep -q \"/ambi/api/companion',1\" $P && grep -q 'id=\"jsLive\"' $P"
check "page (English): translated" "grep -q '>Strip colour<' $R/firmware/wled-usermod/AmbiBottom/ambi_page.html && grep -q 'Back to the calibration' $R/firmware/wled-usermod/AmbiBottom/ambi_page.html"
check "page: its scripts parse (node --check)" "python3 - $P <<'EOF'
import re,subprocess,sys,tempfile
p=open(sys.argv[1],encoding='utf-8').read()
for i,m in enumerate(re.findall(r'<script>(.*?)</script>',p,re.S)):
    f=tempfile.NamedTemporaryFile('w',suffix='.js',delete=False);f.write(m);f.close()
    if subprocess.run(['node','--check',f.name]).returncode: sys.exit(1)
EOF"

kill $SIMPID 2>/dev/null; wait $SIMPID 2>/dev/null
rm -rf "$D"
echo "$OK [ok], $BAD failed"
[ $BAD -eq 0 ] && echo PASS || { echo FAIL; exit 1; }
