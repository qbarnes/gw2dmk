#!/bin/sh
#
# End-to-end tests for gwsim: run the real gw2dmk/dmk2gw/gwhist
# tools against the simulator and verify the results.
#
# Usage: sim/tests/run-tests.sh [build_dir]

# Locate the build directory holding the tools.  The build copies this
# script to build/run-tests via make's built-in "%: %.sh" rule, so it may
# run either from its source path (sim/tests/) or from inside build/.
self_dir=$(cd "$(dirname "$0")" && pwd)
if [ -n "$1" ]; then
	bld=$1				# explicit build dir wins
elif [ -x "$self_dir/gwsim" ]; then
	bld=$self_dir			# running as the copy inside build/
else
	bld=$(cd "$self_dir/../.." && pwd)/build   # running from sim/tests/
fi
# BSD mktemp (macOS) requires an explicit template; GNU's accepts one.
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gw2dmk.XXXXXX")

# "timeout" is GNU coreutils and is not in the macOS base system, where
# it arrives as "gtimeout" from Homebrew/MacPorts coreutils.
if command -v timeout > /dev/null 2>&1; then
	timeout_cmd=timeout
elif command -v gtimeout > /dev/null 2>&1; then
	timeout_cmd=gtimeout
else
	echo "no timeout(1) found; install GNU coreutils" >&2
	exit 1
fi

run_timeout() {
	"$timeout_cmd" "$@"
}

# Isolate the tests from any real user configuration file.
XDG_CONFIG_HOME=$tmp/xdg
export XDG_CONFIG_HOME

gwsim_pid=

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

cleanup() {
	[ -n "$gwsim_pid" ] && kill "$gwsim_pid" 2>/dev/null
	rm -rf "$tmp"
}

trap cleanup EXIT INT TERM

for b in gwsim gw2dmk dmk2gw gwhist mkdmk; do
	[ -x "$bld/$b" ] || fail "$bld/$b not built"
done

# Start gwsim with the given arguments; wait for the pty to appear.
start_gwsim() {
	"$bld/gwsim" --fast -p "$tmp/pty" -s "$tmp/sock" "$@" \
		< /dev/null > "$tmp/gwsim.log" 2>&1 &
	gwsim_pid=$!

	i=0
	while [ ! -e "$tmp/pty" ]; do
		i=$((i + 1))
		[ "$i" -gt 50 ] && fail "gwsim did not start"
		sleep 0.1
	done
}

# Stop gwsim, flushing any dirty media.
stop_gwsim() {
	kill -TERM "$gwsim_pid" 2>/dev/null
	wait "$gwsim_pid" 2>/dev/null
	gwsim_pid=
	rm -f "$tmp/pty" "$tmp/sock"
}

# Send control commands on the socket.
ctl() {
	python3 -c '
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(("\n".join(sys.argv[2:]) + "\n").encode())
time.sleep(0.3)
s.setblocking(False)
try:
    print(s.recv(65536).decode(), end="")
except BlockingIOError:
    pass
' "$tmp/sock" "$@"
}

echo "=== test 1: gw2dmk read path (5.25\" DD, IBM PC bus)"
"$bld/mkdmk" -t 40 -s 2 "$tmp/golden.dmk"
start_gwsim -D 0:525dd -i "0:$tmp/golden.dmk"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -t 40 --force "$tmp/out.dmk" \
	> "$tmp/gw2dmk.log" 2>&1 || \
	{ cat "$tmp/gw2dmk.log"; fail "gw2dmk"; }
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/out.dmk" || \
	fail "read-path sector compare"
# The -q quirks are recorded in byte 5 of the DMK header.
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -t 1 -s 1 -q 0x40 --force \
	"$tmp/outq.dmk" > "$tmp/gw2dmkq.log" 2>&1 || \
	{ cat "$tmp/gw2dmkq.log"; fail "gw2dmk -q"; }
quirks=$(od -An -tu1 -j5 -N1 "$tmp/outq.dmk" | tr -d ' ')
[ "$quirks" = 64 ] || fail "-q 0x40 not in the DMK header (got $quirks)"
stop_gwsim

echo "=== test 2: dmk2gw write path round trip"
"$bld/mkdmk" -t 40 -s 2 -n 1 "$tmp/target.dmk"
start_gwsim -D 0:525dd -i "0:$tmp/target.dmk"
run_timeout 120 "$bld/dmk2gw" -G "$tmp/pty" -d a "$tmp/golden.dmk" \
	> "$tmp/dmk2gw.log" 2>&1 || \
	{ cat "$tmp/dmk2gw.log"; fail "dmk2gw"; }
stop_gwsim	# flushes written media
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/target.dmk" || \
	fail "write-path sector compare"

echo "=== test 3: gwhist"
start_gwsim -D 0:525dd -i "0:$tmp/golden.dmk"
run_timeout 60 "$bld/gwhist" -G "$tmp/pty" > "$tmp/gwhist.log" 2>&1 || \
	{ cat "$tmp/gwhist.log"; fail "gwhist"; }
grep -i "rpm" "$tmp/gwhist.log" || fail "gwhist reported no RPM"
# -T must reach the Greaseweazle as a Set Params command (0x04).
run_timeout 60 "$bld/gwhist" -G "$tmp/pty" -T 20,30 \
	-U "$tmp/gwhistT.gwlog" > "$tmp/gwhistT.log" 2>&1 || \
	{ cat "$tmp/gwhistT.log"; fail "gwhist -T"; }
grep -q '^-> 0x04 ' "$tmp/gwhistT.gwlog" || fail "gwhist -T set no delays"
stop_gwsim

echo "=== test 4: control socket insert/eject/wp"
start_gwsim -D 0:525dd
ctl status | grep -q "no diskette" || fail "status before insert"
ctl "insert 0 $tmp/golden.dmk" | grep -q "inserted" || fail "insert"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -t 5 --force "$tmp/out2.dmk" \
	> "$tmp/gw2dmk2.log" 2>&1 || \
	{ cat "$tmp/gw2dmk2.log"; fail "gw2dmk after insert"; }
# dmk2gw ignores ACK_WRPROT (error checking is stubbed), so verify
# write protection by checking that the image is left untouched.
cp "$tmp/golden.dmk" "$tmp/golden.bak"
"$bld/mkdmk" -t 40 -s 2 -n 1 "$tmp/small.dmk"
ctl "wp 0 on" > /dev/null
run_timeout 60 "$bld/dmk2gw" -G "$tmp/pty" -d a "$tmp/small.dmk" \
	> "$tmp/dmk2gw2.log" 2>&1
ctl "eject 0" | grep -q "ejected" || fail "eject"
cmp -s "$tmp/golden.dmk" "$tmp/golden.bak" || \
	fail "write-protected diskette was modified"
stop_gwsim

echo "=== test 5: Shugart bus, unit 1, V4.1 model"
start_gwsim -m v4.1 -D 1:525dd -i "1:$tmp/golden.dmk"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -B shugart -t 5 --force \
	"$tmp/out3.dmk" > "$tmp/gw2dmk3.log" 2>&1 || \
	{ cat "$tmp/gw2dmk3.log"; fail "gw2dmk on Shugart bus"; }
stop_gwsim

echo "=== test 6: 8\" drive via FDADAP (kind 3)"
"$bld/mkdmk" -t 77 -s 2 -n 26 -l 0x2940 "$tmp/golden8.dmk"
start_gwsim -D 0:8dd -i "0:$tmp/golden8.dmk"
run_timeout 240 "$bld/gw2dmk" -G "$tmp/pty" -t 77 --force "$tmp/out8.dmk" \
	> "$tmp/gw2dmk8.log" 2>&1 || \
	{ cat "$tmp/gw2dmk8.log"; fail "gw2dmk 8-inch"; }
"$bld/mkdmk" -n 26 -c "$tmp/golden8.dmk" "$tmp/out8.dmk" || \
	fail "8-inch sector compare"
stop_gwsim

echo "=== test 7: config file"
mkdir -p "$tmp/xdg/gw2dmk"
cat > "$tmp/xdg/gw2dmk/gw2dmk.ini" <<EOF
; Created by run-tests.sh.
[global]
device = $tmp/pty

[gw2dmk]
tracks = 5
EOF
start_gwsim -D 0:525dd -i "0:$tmp/golden.dmk"
# Default-location config supplies both the device and track count.
run_timeout 120 "$bld/gw2dmk" --force "$tmp/outc5.dmk" \
	> "$tmp/gw2dmkc5.log" 2>&1 || \
	{ cat "$tmp/gw2dmkc5.log"; fail "gw2dmk with default config"; }
ntracks=$(od -An -tu1 -j1 -N1 "$tmp/outc5.dmk" | tr -d ' ')
[ "$ntracks" = 5 ] || fail "config tracks=5 not applied (got $ntracks)"
# Command line overrides the config file's tracks=5.
run_timeout 120 "$bld/gw2dmk" -t 40 --force "$tmp/outc40.dmk" \
	> "$tmp/gw2dmkc40.log" 2>&1 || \
	{ cat "$tmp/gw2dmkc40.log"; fail "gw2dmk config CLI override"; }
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/outc40.dmk" || \
	fail "config-override sector compare"
# --config uses the given file instead of the default one.
cat > "$tmp/alt.ini" <<EOF
[global]
device = $tmp/pty

[gw2dmk]
tracks = 40
EOF
run_timeout 120 "$bld/gw2dmk" --config "$tmp/alt.ini" --force \
	"$tmp/outalt.dmk" > "$tmp/gw2dmkalt.log" 2>&1 || \
	{ cat "$tmp/gw2dmkalt.log"; fail "gw2dmk with --config"; }
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/outalt.dmk" || \
	fail "--config sector compare"
# -C is the short form of --config (attached-value form here).
run_timeout 120 "$bld/gw2dmk" -C"$tmp/alt.ini" --force \
	"$tmp/outC.dmk" > "$tmp/gw2dmkC.log" 2>&1 || \
	{ cat "$tmp/gw2dmkC.log"; fail "gw2dmk with -C"; }
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/outC.dmk" || \
	fail "-C sector compare"
# --noconfig ignores the default-location config entirely: the config's
# device and tracks=5 are dropped, so both must be given explicitly.
run_timeout 120 "$bld/gw2dmk" --noconfig -G "$tmp/pty" -t 40 --force \
	"$tmp/outnc.dmk" > "$tmp/gw2dmknc.log" 2>&1 || \
	{ cat "$tmp/gw2dmknc.log"; fail "gw2dmk with --noconfig"; }
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/outnc.dmk" || \
	fail "--noconfig sector compare"
# Repeating -C is fatal (reserves future series-reading semantics).
if run_timeout 60 "$bld/gw2dmk" -C "$tmp/alt.ini" -C "$tmp/alt.ini" \
	--force "$tmp/outdup.dmk" > "$tmp/gw2dmkdup.log" 2>&1; then
	fail "repeated -C not rejected"
fi
grep -q "given more than once" "$tmp/gw2dmkdup.log" || \
	fail "repeated -C error message"
# -C combined with --noconfig is fatal.
if run_timeout 60 "$bld/gw2dmk" -C "$tmp/alt.ini" --noconfig \
	--force "$tmp/outx.dmk" > "$tmp/gw2dmkx.log" 2>&1; then
	fail "-C with --noconfig not rejected"
fi
grep -q "mutually exclusive" "$tmp/gw2dmkx.log" || \
	fail "-C/--noconfig error message"
# A misspelled setting must be fatal.
printf '[gw2dmk]\nmaxretires = 10\n' > "$tmp/bad.ini"
if run_timeout 60 "$bld/gw2dmk" --config "$tmp/bad.ini" -t 5 --force \
	"$tmp/outbad.dmk" > "$tmp/gw2dmkbad.log" 2>&1; then
	fail "bad config setting not rejected"
fi
grep -q "unknown setting" "$tmp/gw2dmkbad.log" || \
	fail "bad config setting error message"
stop_gwsim

echo "=== test 8: replay (-R) of a -U capture matches the live read"
start_gwsim -D 0:525dd -i "0:$tmp/golden.dmk"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -t 40 --force \
	-U "$tmp/cap.gwlog" "$tmp/live.dmk" > "$tmp/gw2dmkcap.log" 2>&1 || \
	{ cat "$tmp/gw2dmkcap.log"; fail "gw2dmk -U capture"; }
stop_gwsim
# Replay with the capture's options reproduces the DMK byte for byte.
run_timeout 120 "$bld/gw2dmk" --noconfig -R "$tmp/cap.gwlog" -t 40 --force \
	"$tmp/replay.dmk" > "$tmp/gw2dmkrep.log" 2>&1 || \
	{ cat "$tmp/gw2dmkrep.log"; fail "gw2dmk replay"; }
cmp -s "$tmp/live.dmk" "$tmp/replay.dmk" || fail "replay DMK differs"
# Full autodetection (no -t) works from the replayed flux alone.
run_timeout 120 "$bld/gw2dmk" --noconfig -R "$tmp/cap.gwlog" --force \
	"$tmp/replay2.dmk" > "$tmp/gw2dmkrep2.log" 2>&1 || \
	{ cat "$tmp/gw2dmkrep2.log"; fail "gw2dmk replay autodetect"; }
"$bld/mkdmk" -c "$tmp/golden.dmk" "$tmp/replay2.dmk" || \
	fail "replay autodetect sector compare"
# Hardware-only options must be rejected in replay mode.
if run_timeout 60 "$bld/gw2dmk" --noconfig -R "$tmp/cap.gwlog" -d a --force \
	"$tmp/replaybad.dmk" > "$tmp/gw2dmkrbad.log" 2>&1; then
	fail "-R with -d not rejected"
fi
grep -q "does not support" "$tmp/gw2dmkrbad.log" || \
	fail "-R with -d error message"

echo "=== test 9: dmk2gw write-timing options affect the encoded flux"
# -p/--precomp, --dither, and -a/--rateadj were once parsed but discarded.
# Encode the same DMK with different values and confirm the --gwdebug flux
# dump for a mid track changes.  --gwdebug writes gwflux-NN-S.bin into the
# current directory, so each run happens in its own scratch dir.
d2g_flux() {
	# d2g_flux OUTFILE ARGS...: encode golden.dmk and copy the track-20
	# side-0 flux dump to OUTFILE.
	_out=$1; shift
	rm -rf "$tmp/d9" && mkdir -p "$tmp/d9"
	"$bld/mkdmk" -t 40 -s 2 -n 1 "$tmp/d9tgt.dmk"
	start_gwsim -D 0:525dd -i "0:$tmp/d9tgt.dmk"
	( cd "$tmp/d9" && run_timeout 120 "$bld/dmk2gw" --gwdebug -G "$tmp/pty" \
		-d a "$@" "$tmp/golden.dmk" ) > "$tmp/d9.log" 2>&1 || \
		{ cat "$tmp/d9.log"; fail "dmk2gw --gwdebug ($_out)"; }
	stop_gwsim
	[ -f "$tmp/d9/gwflux-20-0.bin" ] || fail "no flux dump ($_out)"
	cp "$tmp/d9/gwflux-20-0.bin" "$_out"
}
d2g_flux "$tmp/f_base.bin"			# defaults: -p 140 -a 1.0, no dither
d2g_flux "$tmp/f_precomp.bin" -p 0,600		# interpolated precomp
d2g_flux "$tmp/f_rateadj.bin" -a 1.02		# faster data rate
# Dither only perturbs the flux when the tick math is fractional, so pair it
# with a precomp value (-p 90) that produces sub-tick rounding to correct.
d2g_flux "$tmp/f_p90.bin"     -p 90
d2g_flux "$tmp/f_dither.bin"  -p 90 --dither
cmp -s "$tmp/f_base.bin" "$tmp/f_precomp.bin" && \
	fail "precomp (-p) did not change the flux"
cmp -s "$tmp/f_base.bin" "$tmp/f_rateadj.bin" && \
	fail "rateadj (-a) did not change the flux"
cmp -s "$tmp/f_p90.bin" "$tmp/f_dither.bin" && \
	fail "dither (--dither) did not change the flux"
# -g was parsed and never used.  Skipping bytes shortens the stream and
# padding ahead of the track (a negative count) lengthens it.
d2g_flux "$tmp/f_ign.bin" -g 200
d2g_flux "$tmp/f_pad.bin" -g -200
sz_base=$(wc -c < "$tmp/f_base.bin")
[ "$(wc -c < "$tmp/f_ign.bin")" -lt "$sz_base" ] || \
	fail "ignore (-g 200) did not shorten the flux"
[ "$(wc -c < "$tmp/f_pad.bin")" -gt "$sz_base" ] || \
	fail "ignore (-g -200) did not lengthen the flux"
# A zero rate adjustment (divide-by-zero) must be rejected, not accepted.
if run_timeout 60 "$bld/dmk2gw" -a 0 -d a "$tmp/golden.dmk" \
	> "$tmp/d9zero.log" 2>&1; then
	fail "rateadj -a 0 not rejected"
fi

echo "=== test 10: dmk2gw reports a failed write"
# Double-stepping a 45-track image asks for cylinder 88, which the
# Greaseweazle refuses.  That must not end in "Done!" and success.
"$bld/mkdmk" -t 45 -s 1 "$tmp/long.dmk"
"$bld/mkdmk" -t 40 -s 2 -n 1 "$tmp/d10tgt.dmk"
start_gwsim -D 0:525dd -i "0:$tmp/d10tgt.dmk"
if run_timeout 120 "$bld/dmk2gw" -G "$tmp/pty" -d a -k 2 -m 2 \
	"$tmp/long.dmk" > "$tmp/d10.log" 2>&1; then
	cat "$tmp/d10.log"; fail "failed write exited 0"
fi
grep -q "Failed to seek" "$tmp/d10.log" || fail "no seek failure reported"
grep -q "Done!" "$tmp/d10.log" && fail "failed write said Done!"
stop_gwsim

echo "=== test 11: dmk2gw -h 2 switches pin 2 once, past track 43"
"$bld/mkdmk" -t 77 -s 2 -n 1 -l 0x2940 "$tmp/d11tgt.dmk"
start_gwsim -D 0:8dd -i "0:$tmp/d11tgt.dmk"
run_timeout 240 "$bld/dmk2gw" -G "$tmp/pty" -d a -k 3 -h 2 \
	-U "$tmp/d11.gwlog" "$tmp/golden8.dmk" > "$tmp/d11.log" 2>&1 || \
	{ cat "$tmp/d11.log"; fail "dmk2gw -h 2"; }
stop_gwsim
# Set Pin is command 0x0f.  Pin 2 goes high when the drive is selected
# and again for track 0, then low once, between the seeks to 43 and 44.
pins=$(grep -c '^-> 0x0f 0x04 0x02' "$tmp/d11.gwlog")
[ "$pins" = 3 ] || fail "-h 2 set pin 2 $pins times, not 3"
awk '/^-> 0x02 0x03 0x2b$/ { seek43 = NR }
     /^-> 0x02 0x03 0x2c$/ { seek44 = NR }
     /^-> 0x0f 0x04 0x02 0x00$/ { low = NR }
     END { exit !(seek43 && low > seek43 && seek44 > low) }' \
	"$tmp/d11.gwlog" || fail "-h 2 did not switch pin 2 at track 44"

echo "=== test 12: logfile and verbosity options"
"$bld/mkdmk" -t 1 -s 1 "$tmp/one.dmk"
"$bld/mkdmk" -t 40 -s 2 -n 1 "$tmp/d12tgt.dmk"
rm -rf "$tmp/d12" && mkdir -p "$tmp/d12"
start_gwsim -D 0:525dd -i "0:$tmp/d12tgt.dmk"
# -u with a one-digit -v logs what the screen shows.
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -t 1 -s 1 -v 3 \
	-u "$tmp/d12/g2d.log" "$tmp/d12/out.dmk" > "$tmp/d12/g2d.out" 2>&1 || \
	{ cat "$tmp/d12/g2d.out"; fail "gw2dmk -u -v 3"; }
cmp -s "$tmp/d12/g2d.log" "$tmp/d12/g2d.out" || \
	fail "gw2dmk -u with one-digit -v did not log the screen output"
# gwhist writes no log unless asked: not with a one-digit -v, to the
# -u file when given, and to gw.log for a two-digit -v without -u.
( cd "$tmp/d12" && run_timeout 60 "$bld/gwhist" -G "$tmp/pty" -v 1 ) \
	> /dev/null 2>&1 || fail "gwhist -v 1"
[ ! -e "$tmp/d12/gw.log" ] || fail "gwhist -v 1 created gw.log"
( cd "$tmp/d12" && run_timeout 60 "$bld/gwhist" -G "$tmp/pty" -v 1 \
	-u gwh.log ) > "$tmp/d12/gwh.out" 2>&1 || fail "gwhist -u"
cmp -s "$tmp/d12/gwh.log" "$tmp/d12/gwh.out" || \
	fail "gwhist -u with one-digit -v did not log the screen output"
( cd "$tmp/d12" && run_timeout 60 "$bld/gwhist" -G "$tmp/pty" -v 11 ) \
	> /dev/null 2>&1 || fail "gwhist -v 11"
[ -s "$tmp/d12/gw.log" ] || fail "gwhist -v 11 created no gw.log"
# dmk2gw: file level 3 adds the samples to level 2, and screen levels
# above 3 show no less than 3 does.
d2g_log() {
	# d2g_log NAME VERBOSITY: write one.dmk, keeping stdout and the log.
	run_timeout 120 "$bld/dmk2gw" -G "$tmp/pty" -d a -k 2 -v "$2" \
		-u "$tmp/d12/$1.log" "$tmp/one.dmk" > "$tmp/d12/$1.out" 2>&1 || \
		{ cat "$tmp/d12/$1.out"; fail "dmk2gw -v $2"; }
}
d2g_log v20 20
d2g_log v30 30
d2g_log v3 3
d2g_log v4 4
[ "$(wc -c < "$tmp/d12/v30.log")" -gt "$(wc -c < "$tmp/d12/v20.log")" ] || \
	fail "dmk2gw -v 30 logged no more than -v 20"
[ "$(wc -c < "$tmp/d12/v4.out")" -ge "$(wc -c < "$tmp/d12/v3.out")" ] || \
	fail "dmk2gw -v 4 printed less than -v 3"
cmp -s "$tmp/d12/v3.log" "$tmp/d12/v3.out" || \
	fail "dmk2gw -u with one-digit -v did not log the screen output"
stop_gwsim

echo "=== test 13: sectors lying across the index are read whole"
# The index pulse lands in a sector's data, between an ID and its data,
# in the gap between sectors, and in the gap at the end of the track.
# -l makes room for the sector that runs on past the index.
"$bld/mkdmk" -t 3 -s 1 "$tmp/skew.dmk"
for skew in 3 12 47 50 86 99; do
	start_gwsim -D "0:525dd,skew=$skew" -i "0:$tmp/skew.dmk"
	run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -d a -k 2 -m 1 -t 3 -s 1 \
		-l 7168 --force "$tmp/skewout.dmk" > "$tmp/skew.log" 2>&1 || \
		{ cat "$tmp/skew.log"; fail "gw2dmk at skew $skew"; }
	stop_gwsim
	"$bld/mkdmk" -c "$tmp/skew.dmk" "$tmp/skewout.dmk" > /dev/null || \
		fail "sector lost at index skew $skew"
	grep -q " 0 unrecovered errors, 0 retries" "$tmp/skew.log" || \
		{ cat "$tmp/skew.log"; fail "errors at index skew $skew"; }
done
# Firmware too old to take a linger time is read for another revolution.
start_gwsim -m f1-old -D "0:525dd,skew=3" -i "0:$tmp/skew.dmk"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -d a -k 2 -m 1 -t 3 -s 1 \
	-l 7168 --force "$tmp/skewout.dmk" > "$tmp/skew.log" 2>&1 || \
	{ cat "$tmp/skew.log"; fail "gw2dmk with old firmware"; }
stop_gwsim
"$bld/mkdmk" -c "$tmp/skew.dmk" "$tmp/skewout.dmk" > /dev/null || \
	fail "sector lost at the index with old firmware"

echo "=== test 14: sectors that do not fit the DMK track are reported"
# With -l 5000 the last two sectors of each track have no room.  That
# once read as "16 good sectors, 0 errors" with a pointer past the end.
start_gwsim -D 0:525dd -i "0:$tmp/skew.dmk"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -d a -k 2 -m 1 -t 3 -s 1 -x 0 \
	-l 5000 --force "$tmp/short.dmk" > "$tmp/short.log" 2>&1 || \
	{ cat "$tmp/short.log"; fail "gw2dmk -l 5000"; }
grep -q "^3 bad tracks, 3 unrecovered errors" "$tmp/short.log" || \
	{ cat "$tmp/short.log"; fail "-l 5000 lost sectors unreported"; }
# No IDAM pointer may point past the track.
od -An -v -tu2 -j16 -N128 "$tmp/short.dmk" | tr -s ' ' '\n' | \
	awk 'NF && ($1 % 16384) >= 5000 { bad = 1 } END { exit bad }' || \
	fail "-l 5000 left an IDAM pointer past the track end"
# The same disk with its index skewed has a sector across the index
# that the default track length cannot hold.
stop_gwsim
start_gwsim -D "0:525dd,skew=3" -i "0:$tmp/skew.dmk"
run_timeout 120 "$bld/gw2dmk" -G "$tmp/pty" -d a -k 2 -m 1 -t 3 -s 1 -x 0 \
	--force "$tmp/short2.dmk" > "$tmp/short2.log" 2>&1 || \
	{ cat "$tmp/short2.log"; fail "gw2dmk at skew 3"; }
grep -q " 0 unrecovered errors" "$tmp/short2.log" && \
	{ cat "$tmp/short2.log"; fail "cut-off sector unreported"; }
stop_gwsim

echo "=== test 15: option handling"
# These need no Greaseweazle: each ends in the usage message, which
# shows the settings in effect, or in an error.
opt_usage() {
	# opt_usage ARGS...: run gw2dmk with no DMK file so it prints usage.
	run_timeout 60 "$bld/gw2dmk" --noconfig "$@" 2>&1
}
# -a takes 0 to 3; 2 and 3 once collapsed to 1.
for a in 0 1 2 3; do
	opt_usage -a "$a" | grep -q "^  -a alternate .*\[$a\]\$" || \
		fail "-a $a not kept"
done
# Out-of-range values are refused rather than run with.  -g -20000 once
# wrote 20,000 bytes into a 12,896-byte track buffer.
for bad in "-g -20000" "-g 20000" "-i 20000" "-i -2" "-l 100" "-l 16000" \
	   "-z 8" "-z -1"; do
	# shellcheck disable=SC2086
	opt_usage $bad > "$tmp/optbad.log"
	grep -q "must be" "$tmp/optbad.log" || fail "$bad not rejected"
done
for good in "-g -200" "-g 200" "-i 96" "-i -1" "-l 6500" "-l 12896" "-z 7"; do
	# shellcheck disable=SC2086
	opt_usage $good > "$tmp/optgood.log"
	grep -q "must be" "$tmp/optgood.log" && fail "$good rejected"
done

echo "=== all tests passed"
