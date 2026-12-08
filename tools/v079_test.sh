#!/bin/bash
# v0.79: the boot intro's end follows the TV (video 2026-12-06 21:48): blue | yellow stay full to 15.8 s, the left
# side dims to 16.6 s, the right to 17.2 s (was 13.5 / 16.0 / 16.6: the strip ended ~1 s before the TV's sides).
T=$(cd "$(dirname "$0")" && pwd); R=$(cd "$T/.." && pwd)
SIM=${SIM:-$R/build/esp_app_sim}; HP=18583; SPORT=21983; H=http://127.0.0.1:$HP
D=$(mktemp -d); OK=0; BAD=0
ok() { echo "[ok] $1"; OK=$((OK+1)); }
bad() { echo "[FAIL] $1"; BAD=$((BAD+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
A=$R/firmware/wled-usermod/lib/AmbiBottomEsp/src/ambi_bottom_app.cpp
U_H=$R/firmware/wled-usermod/AmbiBottom/usermod_ambibottom.h
check "usermod: version v0.79-beta or later" "grep -qE '#define AMBIBOTTOM_VERSION \"v0\.(79|[89][0-9])' $U_H"
check "keys: 15.8 blue | yellow, 16.6 dark | yellow, 17.2 dark (the end)" "grep -q '{15.8, {66, 133, 244}, {251, 188, 5}}' $A && grep -q '{16.6, {0, 0, 0}, {251, 188, 5}}' $A && grep -q '{17.2, {0, 0, 0}, {0, 0, 0}}' $A && ! grep -q '{13.5, {66' $A"
check "page files up to date" "python3 $T/make_esp_page.py --check > /dev/null"
st() { curl -s "$H/ambi/api/state"; }
probe() { st | python3 -c '
import json,sys
d=json.load(sys.stdin);L=(d.get("output") or {}).get("leds") or [];i=d.get("intro")
f=lambda c:",".join(str(v) for v in c[:3])
print((str(i["t"]) if i else "none"),(str(i["length"]) if i else "-"),f(L[0]),f(L[-1]))'; }
dom() { python3 -c "import sys;r,g,b=map(int,'$1'.split(','));sys.exit(0 if eval('$2') else 1)"; }
AMBI_SIM_INTRO_LEN=17.2 AMBI_SIM_POWER_ON=1 AMBI_SIM_WHITE_AFTER=0 AMBI_SIM_PROFILE=1 "$SIM"   "$D/s" $HP $SPORT 3 >> "$D/sim.log" 2>&1 & SIMP=$!
for i in $(seq 1 30); do curl -s -o /dev/null $H/ambi && break; sleep 0.1; done
sleep 16.3; read -r T1 LEN L1 R1 <<< "$(probe)"; echo "  t=$T1 length=$LEN left=$L1 right=$R1"
check "length 17.2 in the state" "[ \"$LEN\" = 17.2 ]"
check "t ~15.3: the left end still full blue, the right end yellow (no early dimming)" "dom $L1 'b>r and b>g and b>20' && dom $R1 'r>3*b and g>3*b and r>20'"
sleep 1.4; read -r T2 LEN2 L2 R2 <<< "$(probe)"; echo "  t=$T2 left=$L2 right=$R2"
check "t ~16.7: the left side dimmed, the right still yellow" "dom $L2 'b<12' && dom $R2 'r>3*b and r>10'"
sleep 1.5; read -r T3 LEN3 L3 R3 <<< "$(probe)"
check "after 17.2 s: over" "[ \"$T3\" = none ]"
kill $SIMP 2>/dev/null; wait 2>/dev/null
echo "v0.79: $OK ok, $BAD failed"; [ $BAD -eq 0 ] && rm -rf "$D" || echo "(logs in $D)"
