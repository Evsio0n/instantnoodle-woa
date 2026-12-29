#!/bin/sh
# SPDX-License-Identifier: MIT
# Every test that runs on a development machine (macOS or Linux, clang and Python 3); no phone needed.
#
#   sh tools/test.sh           all
#   sh tools/test.sh op8dxv    those of one driver
#
# A test that needs a tool this computer does not have (iasl and acpiexec, ffmpeg) is left out and named. The three op8mdm
# tests that read a copy of the phone's own modem_a partition are run by hand, see drivers/modem/op8mdm/tests/run.sh.
set -u
cd "$(dirname "$0")/.."
root=$PWD; only=${1:-}; out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
strict="-std=c11 -Wall -Wextra"

# host NAME FOLDER TEST SOURCES...: compile FOLDER/tests/TEST.c with the driver's own sources, and run it
host() {
  name=$1; folder=$2; test=$3; shift 3
  [ -z "$only" ] || [ "$only" = "$name" ] || return 0
  (cd "$folder" && clang $strict -Wno-unused-parameter -Itests -Itests/host -Isrc -I"$root/drivers" "tests/$test.c" "$@" -o "$out/$name-$test" -lpthread &&
    "$out/$name-$test") > "$out/$name-$test.log" 2>&1
  report "$name $test" $? "$out/$name-$test.log"
}
# other NAME TEST TOOLS COMMAND...: any other test, left out without its tools
other() {
  name=$1; test=$2; tools=$3; shift 3
  [ -z "$only" ] || [ "$only" = "$name" ] || return 0
  for t in $tools; do command -v "$t" > /dev/null || { echo "left out  $name $test ($t not found)"; return 0; }; done
  "$@" > "$out/$name-$test.log" 2>&1
  report "$name $test" $? "$out/$name-$test.log"
}
report() {
  if [ "$2" -eq 0 ]; then echo "ok        $1"; else echo "FAILED    $1"; sed 's/^/          /' "$3" | tail -15; : > "$out/failed"; fi
}
venus() {
  ffmpeg -v error -f lavfi -i testsrc2=size=640x360:rate=30 -frames:v 60 -c:v libvpx-vp9 -g 30 "$out/stream.ivf" &&
    (cd drivers/video/op8venus && clang -O1 -Wall -Wextra -fsanitize=address,undefined -Isrc -I"$root/drivers" tests/test_sim.c src/hfi.c src/session.c \
      src/core/bufsize.c src/core/hfi_pkt.c src/core/hfi_queue.c -o "$out/test_sim") && (cd "$out" && mkdir -p sim && ./test_sim stream.ivf)
}

host op8adsp drivers/audio/op8adsp test_guard src/guard.c &
host op8dp drivers/display/op8dp test_dp src/core/dp_aux.c src/core/dp_panel.c src/core/dp_phy.c &
host ponwake drivers/input/ponwake test_volbus src/volbus.c &
host op8pep drivers/power/op8pep test_dp_clock &
host op8pep drivers/power/op8pep test_rot &
host op8pep drivers/power/op8pep test_rpmh src/rpmh/cmd_db.c src/rpmh/rsc.c src/rpmh/vote.c &
host op8slpi drivers/sensors/op8slpi test_motion src/core/see_motion.c src/core/registry_read.c src/core/see_light.c &
host op8dxv drivers/video/op8dxv test_defer src/core/defer.c &
host op8dxv drivers/video/op8dxv test_fit src/core/fit.c &
host op8dxv drivers/video/op8dxv test_head src/core/vp9_head.c &
for case_name in test_batch test_vp9_pair test_overlap; do
  host op8dxv drivers/video/op8dxv "$case_name" src/core/defer.c -DOP8_DXV_UHD_PIPELINE=1 \
    -DOP8_DXV_DRAW_USE=1 -DOP8_VP9_TIMELINE=1 -DOP8_DXV_DEFER_VISIBLE=1 -DOP8_DXV_SCOPED_PRESENT=1 \
    -DOP8_VP9_BATCH=1 -DOP8_DXV_VP9_PAIR=1 &
done
host op8dxv drivers/video/op8dxv test_overlay &
host op8dxv drivers/video/op8dxv test_outline -lm &
host op8venus drivers/video/op8venus test_counters &
host op8venus drivers/video/op8venus test_pair_tag &
host op8venus drivers/video/op8venus test_nv12_copy &
other op8venus test_batch_bridge python3 python3 -B drivers/video/op8venus/tests/test_batch_bridge.py &
wait
other op8venus test_sim ffmpeg venus &
other op8mdm tests "" sh drivers/modem/op8mdm/tests/run.sh &
other qcdx test_panel_rom "iasl acpiexec" python3 -B drivers/display/qcdx/tests/test_panel_rom.py &
other op8audiodma test_board_iort "" python3 -B experimental/op8audiodma/acpi/test_board_iort.py &
wait
[ ! -e "$out/failed" ]
