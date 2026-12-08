#!/bin/bash
# v0.72: the strip follows the TV's single lamp commands (PUT /lights/<id>/state) while no stream comes;
# group commands alone start nothing; one counted log line for them; the new timing defaults.
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18538; SPORT=21948; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
mkdir -p "$D/state"
"$SIM" "$D/state" $HP $SPORT 5 >> "$D/sim.log" 2>&1 & SIMPID=$!
sleep 0.8
curl -s -XPOST $H/sim/press > /dev/null
RESP=$(curl -s -XPOST $H/api -d '{"devicetype":"v072#test","generateclientkey":true}')
U=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["username"])')
K=$(echo "$RESP" | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["clientkey"])')
[ -n "$U" ] && ok "paired" || bad "paired"
hue() { curl -s $H/ambi/api/state | python3 -c 'import json,sys;print(json.load(sys.stdin)["sources"]["hue"]["status"])'; }
leds() { curl -s $H/sim/leds | python3 -c '
import json,sys;d=json.load(sys.stdin);L=d["leds"]
if not L: print("none"); sys.exit()
r=sum(l[0] for l in L);g=sum(l[1] for l in L);b=sum(l[2] for l in L);print(r,g,b)'; }
put() { curl -s -o /dev/null -XPUT "$H/api/$U/lights/$1/state" -d "$2"; }
# group commands only (the TV sends one when a stream ends): nothing starts
for i in 1 2 3 4 5 6 7 8; do curl -s -o /dev/null -XPUT "$H/api/$U/groups/0/action" -d '{"on":true,"bri":254,"xy":[0.6,0.3]}'; done
sleep 0.3
check "8 group commands alone: hue not «rest»" "[ \"$(hue)\" != rest ]"
# single lamp commands, red, 2 rounds
for k in 1 2; do for l in 1 2 3 4 5; do put $l '{"on":true,"bri":254,"xy":[0.68,0.31],"transitiontime":0}'; done; done
sleep 0.4
check "after 10 lamp commands: hue «rest»" "[ \"$(hue)\" = rest ]"
L1=$(leds); echo "  leds sum: $L1"
check "the strip shows red (R > 2 G, R > 2 B, R > 0)" "python3 -c 'r,g,b=map(int,\"$L1\".split());import sys;sys.exit(0 if r>0 and r>2*g and r>2*b else 1)'"
# a glide: blue over 1 s (transitiontime 10)
for l in 1 2 3 4 5; do put $l '{"xy":[0.15,0.06],"transitiontime":10}'; done
sleep 0.45; M=$(leds); sleep 0.9; E=$(leds); echo "  mid: $M  end: $E"
check "transitiontime 10: halfway the strip is between red and blue, at the end blue" "python3 -c '
m=list(map(int,\"$M\".split()));e=list(map(int,\"$E\".split()));import sys
sys.exit(0 if m[0]>e[0] and m[2]>0 and e[2]>e[0] else 1)'"
# off -> dark
for l in 1 2 3 4 5; do put $l '{"on":false,"transitiontime":0}'; done
sleep 1.1  # the 0.8 s fade to dark
check "on:false -> the strip dark" "python3 -c 'v=list(map(int,\"$(leds)\".split()));import sys;sys.exit(0 if max(v)<=5*39 else 1)'"
LOG=$(curl -s $H/ambi/api/log); echo "$LOG" | python3 -c '
import json,sys;d=json.load(sys.stdin);L=d.get("lines") if isinstance(d,dict) else d
[print("  log:",l) for l in L[-6:]]' 
check "20 lamp commands = counted lines (split only by the «follows them» line), no per-lamp lines" "echo '$LOG' | python3 -c '
import json,sys;d=json.load(sys.stdin);L=d.get(\"lines\") if isinstance(d,dict) else d
x=[l for l in L if \"lights/*/state\" in l[\"e\"]];y=[l for l in L if \"/lights/1/state\" in l[\"e\"]]
sys.exit(0 if len(x)<=2 and sum(l.get(\"n\",1) for l in x)==20 and not y else 1)'"
check "log: «the strip follows them»" "echo '$LOG' | grep -q 'the strip follows them'"
DG=$(curl -s $H/ambi/api/diag)
check "diag: rest_cmds 20, rest_episodes 1" "echo '$DG' | python3 -c '
import json,sys;a=json.load(sys.stdin)[\"app\"];sys.exit(0 if a[\"rest_cmds\"]==20 and a[\"rest_episodes\"]==1 and a[\"rest_frames\"]>10 else 1)'"
sleep 3.3
check "3 s without commands: not «rest» any more" "[ \"$(hue)\" != rest ]"
check "log: «Single lamp commands stopped»" "curl -s $H/ambi/api/log | grep -q 'Single lamp commands stopped'"
# the stream wins: lamp commands keep coming, a stream starts -> «live», the commands are no longer drawn
G=$(curl -s -XPOST $H/api/$U/groups -d '{"lights":["1","2","3","4","5"],"type":"Entertainment","class":"TV"}' | python3 -c 'import json,sys;print(json.load(sys.stdin)[0]["success"]["id"])')
( for k in $(seq 1 40); do for l in 1 2 3 4 5; do put $l '{"on":true,"bri":200,"xy":[0.68,0.31]}'; done; sleep 0.1; done ) & PP=$!
sleep 0.6
check "commands again: «rest»" "[ \"$(hue)\" = rest ]"
curl -s -o /dev/null -XPUT $H/api/$U/groups/$G -d '{"stream":{"active":true}}'
if [ -x "$T/sender" ]; then
  SENDER_HOST=127.0.0.1 SENDER_LAMPS=5 "$T/sender" "$U" "$K" $SPORT 3 > "$D/snd" 2>&1 & SP=$!
  sleep 2
  check "stream + commands: «live» (the stream wins)" "[ \"$(hue)\" = live ]"
  check "log: «Stream back»" "curl -s $H/ambi/api/log | grep -q 'Stream back'"
  wait $SP
else bad "no $T/sender"; fi
kill $PP 2>/dev/null; wait $PP 2>/dev/null
S=$(curl -s $H/ambi/api/settings/strip)
check "defaults: smooth 0, rise 0, fade_out 800" "echo '$S' | python3 -c '
import json,sys;d=json.load(sys.stdin)[\"defaults\"];sys.exit(0 if d[\"smooth_ms\"]==0 and d[\"rise_ms\"]==0 and d[\"fade_out_ms\"]==800 else 1)'"
kill $SIMPID 2>/dev/null; rm -rf "$D"
echo "$OK [ok], $BAD failed"; [ $BAD = 0 ] && echo PASS || echo FAIL
