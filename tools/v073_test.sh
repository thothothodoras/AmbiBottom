#!/bin/bash
# v0.73: stream.active goes back to false after 10 s without stream data (as a Hue bridge does);
# the lamp-command brightness scale (see the HANDOFF entry of v0.73).
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18541; SPORT=21951; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
curl -s -XPOST -d '{"action":"start"}' $H/ambi/api/service > /dev/null
curl -s -XPOST $H/sim/press > /dev/null
RESP=$(curl -s -XPOST $H/api -d '{"devicetype":"v073#test","generateclientkey":true}')
U=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["username"])')
K=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["clientkey"])')
G=$(curl -s -XPOST $H/api/$U/groups -d '{"lights":["1","2","3","4","5"],"type":"Entertainment","class":"TV"}' | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["id"])')
gactive() { curl -s $H/api/$U/groups/$G | python3 -c 'import json,sys;print(json.load(sys.stdin)["stream"]["active"])'; }
rel() { curl -s $H/ambi/api/diag | python3 -c 'import json,sys;print(json.load(sys.stdin)["app"]["stream_releases"])'; }
# 1) stream.active=true and no handshake / frames at all -> released after ~10 s
curl -s -o /dev/null -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}'
sleep 5
check "5 s after stream.active=true with no data: still active" "[ \"$(gactive)\" = True ]"
sleep 7.5
check "12.5 s: stream.active false again (released by us)" "[ \"$(gactive)\" = False ]"
check "diag stream_releases 1" "[ \"$(rel)\" = 1 ]"
check "log: «stream.active back to false»" "curl -s $H/ambi/api/log | grep -q 'stream.active back to false'"
# 2) a real stream for 4 s: not released while frames come; released ~10 s after the last frame
curl -s -o /dev/null -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}'
if [ -x "$T/sender" ]; then
  SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$T/sender" "$U" "$K" $SPORT 4 > "$D/snd" 2>&1
  check "during / right after 4 s of frames: active" "[ \"$(gactive)\" = True ]"
  sleep 6
  check "6 s after the last frame: still active" "[ \"$(gactive)\" = True ]"
  sleep 6
  check "12 s after the last frame: released" "[ \"$(gactive)\" = False ] && [ \"$(rel)\" = 2 ]"
else bad "no $T/sender"; fi
# 3) the TV can start again: active=true -> stream -> live
curl -s -o /dev/null -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}'
SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$T/sender" "$U" "$K" $SPORT 3 > "$D/snd2" 2>&1 & SP=$!
sleep 1.5
check "after a release the TV streams again: hue live" "[ \"\$(curl -s $H/ambi/api/state | python3 -c 'import json,sys;print(json.load(sys.stdin)[\"sources\"][\"hue\"][\"status\"])')\" = live ]"
wait $SP
# 3b) v0.73.3: a silent session (the sender killed, no close_notify) is not released by us while it is open;
# the DTLS server itself ends it after its 5 s idle timeout (as always), and only then stream.active goes back
SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$T/sender" "$U" "$K" $SPORT 30 > "$D/snd3" 2>&1 & SP=$!
sleep 2; kill -9 $SP 2>/dev/null; wait $SP 2>/dev/null
sleep 3
check "3 s after a silent (killed) sender: still active" "[ \"$(gactive)\" = True ] && [ \"$(rel)\" = 2 ]"
sleep 9
check "12 s: the DTLS idle timeout (5 s) closed the session, then released" "[ \"$(gactive)\" = False ] && [ \"$(rel)\" = 3 ]"
check "the release came after «session ended» (never while a session is open)" "grep -q 'no data for' \"$D/sim.log\""
# 4) the lamp-command scale: bri 85 (= the TV's black in that mode) -> the LED black, as with the stream's floor
sleep 2.5
curl -s $H/ambi/api/settings/strip | python3 -c 'import json,sys;d=json.load(sys.stdin)["settings"];d["black_mode"]="led";print(json.dumps(d))' > "$D/strip.json"
curl -s -o /dev/null -XPOST -H 'Content-Type: application/json' --data-binary @"$D/strip.json" $H/ambi/api/settings/strip
check "black_mode led set for the scale check" "[ \"\$(curl -s $H/ambi/api/settings/strip | python3 -c 'import json,sys;print(json.load(sys.stdin)[\"settings\"][\"black_mode\"])')\" = led ]"
put() { curl -s -o /dev/null -XPUT "$H/api/$U/lights/$1/state" -d "$2"; }
for k in 1 2 3; do for l in 1 2 3 4 5; do put $l '{"on":true,"bri":85,"xy":[0.3142,0.3264],"transitiontime":0}'; done; done
sleep 0.6
L=$(curl -s $H/sim/leds | python3 -c 'import json,sys;L=json.load(sys.stdin)["leds"];print(max(max(l[:3]) for l in L) if L else -1)')
check "lamp commands at bri 85 (the TV's black there): every LED <= 2 (the LED black), was ~33 % white in v0.72" "[ $L -ge 0 ] && [ $L -le 2 ]"
for k in 1 2; do for l in 1 2 3 4 5; do put $l '{"on":true,"bri":254,"xy":[0.3142,0.3264],"transitiontime":0}'; done; done
sleep 0.6
L2=$(curl -s $H/sim/leds | python3 -c 'import json,sys;L=json.load(sys.stdin)["leds"];print(max(max(l[:3]) for l in L) if L else -1)')
check "bri 254: bright (max LED > 60)" "[ $L2 -gt 60 ]"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
