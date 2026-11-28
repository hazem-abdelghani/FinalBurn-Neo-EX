#!/bin/bash
# The checks that need no game and no Windows PC: the real netplay.c run as host and guests under Wine (2, 3 and 4 PCs, and a cut
# connection that has to come back), and the 4-way stick filter on its own. Run it from the source folder: tools/selftest.sh
set -u
CC=${CC:-x86_64-w64-mingw32-gcc}
T=$(mktemp -d)
export WINEDEBUG=-all WINEPREFIX=${WINEPREFIX:-$T/prefix}
fail=0
command -v wine >/dev/null || { echo "Wine is not installed: netplay checks skipped"; exit 0; }
[ -d "$WINEPREFIX" ] && [ -f "$WINEPREFIX/system.reg" ] || { wineboot --init >/dev/null 2>&1; wineserver -w; }     # a new Wine prefix takes a while to be made

$CC -DNP_TEST -I. -o "$T/nettest.exe" tools/nettest/nettest.c netplay.c upnp.c -lws2_32 -liphlpapi -lole32 -loleaut32 -luuid || exit 1

run() {  # run <pcs> [drop]
  local n=$1 drop=${2:-}
  rm -f "$T"/out_*.txt
  wine "$T/nettest.exe" h "$n" $drop > "$T/out_h.txt" 2>&1 &
  sleep 3
  for i in $(seq 1 $((n-1))); do wine "$T/nettest.exe" g "$n" $drop > "$T/out_g$i.txt" 2>&1 & sleep 1; done
  sleep 14
  wineserver -k 2>/dev/null; sleep 1
  local ref; ref=$(grep '^f255' "$T/out_h.txt")
  [ -n "$ref" ] || { echo "FAIL $n PCs $drop: the host got no frames"; fail=1; return; }
  for f in "$T"/out_g*.txt; do
    [ "$(grep '^f255' "$f")" = "$ref" ] || { echo "FAIL $n PCs $drop: $(basename "$f") differs from the host"; fail=1; return; }
  done
  [ -z "$drop" ] || grep -q "connection is back" "$T/out_h.txt" || { echo "FAIL $n PCs $drop: no reconnect"; fail=1; return; }
  echo "ok   $n PCs $drop"
}
command -v wine >/dev/null || { echo "Wine is not installed: netplay checks skipped"; exit 0; }
run 2; run 3; run 4; run 2 drop

# the 4-way filter (the function of input.c, on its own)
cat > "$T/fw.c" <<'EOC'
#include <stdio.h>
#define RETRO_DEVICE_ID_JOYPAD_UP 4
#define RETRO_DEVICE_ID_JOYPAD_DOWN 5
#define RETRO_DEVICE_ID_JOYPAD_LEFT 6
#define RETRO_DEVICE_ID_JOYPAD_RIGHT 7
#define FB_MAX_PLAYERS 4
EOC
sed -n '/^static unsigned four_way_filter/,/^}/p' input.c >> "$T/fw.c"
cat >> "$T/fw.c" <<'EOC'
int main(void){ unsigned u=1<<4,d=1<<5,l=1<<6,r=1<<7; unsigned in[]={r,r|u,r|u,u,u|l,0,u|r|d,l|r}; unsigned want[]={r,r,r,u,u,0,r,0}; int bad=0;
  for(int i=0;i<8;i++) if(four_way_filter(0,in[i])!=want[i]){printf("four_way step %d wrong\n",i);bad=1;} return bad; }
EOC
gcc -o "$T/fw" "$T/fw.c" && "$T/fw" && echo "ok   4-way filter" || { echo "FAIL 4-way filter"; fail=1; }
rm -rf "$T"
exit $fail
