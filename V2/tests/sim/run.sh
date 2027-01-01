#!/bin/bash
# Runs the real firmware of both boards against each other on a PC. Needs g++ and Linux. About five minutes.
#   run.sh              all scenarios      run.sh print cut     just those      SIM_VERBOSE=1 shows the boards' own output
cd "$(dirname "$0")" || exit 1
out="${TMPDIR:-/tmp}/uv_v2_sim"; mkdir -p "$out"
M=../../MainBoard; P=../../PrintHead
F="-std=gnu++20 -O1 -g -Wall -Wextra -pthread -Iarduino"
${CXX:-g++} $F -I$P -o "$out/head" head_sim.cpp common.cpp $P/HeadProtocol.cpp $P/ZAxis.cpp $P/LedDriver.cpp & a=$!
${CXX:-g++} $F -I$M -o "$out/main" main_sim.cpp common.cpp $M/{Printer,Motion,HeadClient,PrintPlan,Settings,LightSensor}.cpp & b=$!
wait $a && wait $b || exit 1
s=("$@"); [ $# = 0 ] && s=(print noise cancel cut estop-lit reboot home stuck estop-move hot refuse match dim nolight)
bad=0
for ((i = 0; i < ${#s[@]}; i += 2)); do               # two at a time: each keeps about two cores busy
  pids=()
  for n in "${s[@]:i:2}"; do timeout 150 "$out/main" "$out/head" "$n" > "$out/$n.log" 2>&1 & pids+=($!); done
  for p in "${pids[@]}"; do wait $p || bad=$((bad + 1)); done
  for n in "${s[@]:i:2}"; do cat "$out/$n.log"; done
done
echo "$((${#s[@]} - bad)) of ${#s[@]} scenarios passed"
exit $((bad > 0))
