#!/bin/bash
# v0.65: packed capture pages (fmt=bin) = the JSON rows; the stuck-stream nudge (stream active, lamp checks,
# no frames 60 s -> 503); black_mode auto and the RGBW settings over the page API; the squeezed page.
# (The crash-counter reset, the security banner data and the bus_white diag run only on the ESP.)
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18531; SPORT=21941; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
js() { python3 -c "import json,sys;d=json.load(sys.stdin);print($1)"; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
curl -s -XPOST -d '{"action":"start"}' $H/ambi/api/service > /dev/null
curl -s -XPOST $H/sim/press > /dev/null
RESP=$(curl -s -XPOST $H/api -d '{"devicetype":"v065#test","generateclientkey":true}')
U=$(echo "$RESP" | js 'd[0]["success"]["username"]'); K=$(echo "$RESP" | js 'd[0]["success"]["clientkey"]')
G=$(curl -s -XPOST $H/api/$U/groups -d '{"lights":["1","2","3","4","5"],"type":"Entertainment","class":"TV"}' | js 'd[0]["success"]["id"]')
curl -s -XPOST -d '{"on":true}' $H/ambi/api/capture > /dev/null
curl -s -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}' > /dev/null
SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$T/sender" "$U" "$K" $SPORT 4 > "$D/snd" 2>&1
sleep 0.5  # the last frames in flight land before the JSON / packed pages are compared (one flaky run 2026-11-29)
cat > "$D/c.py" <<'PY'
import sys, json, urllib.request
sys.path.insert(0, sys.argv[1]); import capbin
b = sys.argv[2]
j = json.loads(urllib.request.urlopen(b + "/capture?from=0").read())
raw = urllib.request.urlopen(b + "/capture?from=0&fmt=bin").read()
p = capbin.decode(raw)
same = all(a[:19] == c[:19] and a[29:35] == c[29:35] for a, c in zip(j["rows"], p["rows"]))
per = (len(raw) - capbin._HEAD.size) / max(1, len(p["rows"]))
q = capbin.page(b, 0)
print(int(same and len(p["rows"]) >= 40 and per == 47 and q["rows"] == p["rows"]))
PY
check "fmt=bin: the same rows as JSON, 47 B a row, capbin.page reads it" "[ \$(python3 '$D/c.py' '$T' $H/ambi/api) = 1 ]"
check "lamp check while frames are fresh: 200" "[ \$(curl -s -o /dev/null -w '%{http_code}' $H/api/$U/lights/1) = 200 ]"
echo "   (waiting 62 s with the stream active and no frames ...)"; sleep ${V065_WAIT:-62}
check "v0.69.1: stream active, no frames for 60 s: the lamp check still answers 200 (the stuck nudge is off)" "[ \$(curl -s -o /dev/null -w '%{http_code}' $H/api/$U/lights/1) = 200 ]"
curl -s -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":false}}' > /dev/null
check "stream off: lamp check 200 again" "[ \$(curl -s -o /dev/null -w '%{http_code}' $H/api/$U/lights/1) = 200 ]"
S=$H/ambi/api/settings/strip
check "black_mode auto + rgbw over the strip API" "[ \"\$(curl -s -XPOST -d '{\"black_mode\":\"auto\",\"rgbw\":true,\"w_r\":0.9,\"w_g\":0.8,\"w_b\":0.6}' $S | js 'd[\"settings\"][\"black_mode\"],d[\"settings\"][\"rgbw\"],d[\"settings\"][\"w_b\"]')\" = 'auto True 0.6' ]"
curl -s -XPOST -d '{"black_mode":"tv","rgbw":false,"w_r":1,"w_g":1,"w_b":1}' $S > /dev/null
GZ=$(python3 -c "import re;h=open('$R/firmware/wled-usermod/AmbiBottom/ambi_page_gz.h').read();m=re.search(r'AMBI_PAGE_GZ\[\][^{]*\{(.*?)\};',h,re.S);print(len(re.findall(r'\d+',m.group(1))))")
check "the squeezed page: $GZ B gz < 70000 (the page budget)" "[ $GZ -lt 70000 ]"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
