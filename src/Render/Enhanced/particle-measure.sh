#!/bin/sh
# The particle pass's cascade shadows (enhanced.particleShadows), per pixel
# against per vertex (enhanced.particleVertexShadows), on this machine's GPU.
#
#   src/Render/Enhanced/particle-measure.sh [--game DIR --demo NAME [--demo-camera FILE] [--seconds N]] [--out DIR]
#
# 1. partbench (Enhanced/partbench.cpp): the particle pass alone, GPU time a
#    pass for each variant (retail, frag-soft, vert-soft, frag-pcf, vert-pcf)
#    at 1, 4, 16 and 64 screens of overdraw and 20000 small sprites, at
#    1920x1080 and 2560x1440, the column in the soft cascade (15 m) and in
#    the PCF one (40 m); and each vertex variant's picture against its
#    fragment variant's (the PNGs are kept).
# 2. With --game and --demo: the demo played three times with --enhanced
#    and BF2142_FRAME_STATS=10, particleShadows off, on (per pixel), on per
#    vertex; the frame times and the particles' overdraw (particle-stats).
#    The game presents with vsync, so its fps stops at the refresh rate:
#    the frame and draw times are what to compare.
#
# Everything goes to DIR (particle-measure-<date> by default); summary.txt
# holds the figures.
set -eu
cd "$(dirname "$0")/../../.."

game="" demo="" camera="" seconds=90
out="particle-measure-$(date +%Y%m%d-%H%M%S)"
while [ $# -gt 0 ]; do
	case "$1" in
	--game) game="$2"; shift 2 ;;
	--demo) demo="$2"; shift 2 ;;
	--demo-camera) camera="$2"; shift 2 ;;
	--seconds) seconds="$2"; shift 2 ;;
	--out) out="$2"; shift 2 ;;
	*) echo "particle-measure: unknown option $1" >&2; exit 2 ;;
	esac
done

build=build/release
if [ ! -f "$build/build.ninja" ]; then
	cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
fi
targets=partbench
[ -n "$game" ] && targets="$targets bf2142"
nice ninja -C "$build" -j 6 $targets

mkdir -p "$out"
summary="$out/summary.txt"
{
	echo "particle-measure $(date)"
	echo "commit $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
	uname -a
} > "$summary"

bench="$build/src/Render/partbench"
run_bench() {
	name="$1"; shift
	echo "== partbench $name" | tee -a "$summary"
	"$bench" --out "$out/$name" "$@" | tee -a "$summary"
}
run_bench 1080p-15m --width 1920 --height 1080 --distance 15 --overdraw 1,4,16,64 --small 20000
run_bench 1080p-40m --width 1920 --height 1080 --distance 40 --overdraw 1,4,16,64
run_bench 1440p-15m --width 2560 --height 1440 --distance 15 --overdraw 1,4,16 --small 20000

if [ -n "$game" ] && [ -n "$demo" ]; then
	set -- --game "$game" --demo "$demo" --enhanced
	[ -n "$camera" ] && set -- "$@" --demo-camera "$camera"
	for mode in off fragment vertex; do
		case "$mode" in
		off) flags="+enhanced.particleShadows 0" ;;
		fragment) flags="+enhanced.particleShadows 1 +enhanced.particleVertexShadows 0" ;;
		vertex) flags="+enhanced.particleShadows 1 +enhanced.particleVertexShadows 1" ;;
		esac
		log="$out/game-$mode.log"
		echo "== game, particle shadows $mode ($seconds s)" | tee -a "$summary"
		# shellcheck disable=SC2086 # the flags are words
		BF2142_FRAME_STATS=10 timeout -s INT "$seconds" "$build/src/Main/bf2142" "$@" $flags > "$log" 2>&1 || true
		# The windows after the first (loading): mean frame and draw ms, fps;
		# the particles' overdraw means.
		awk '
			/^frame-stats:/ {
				n++
				if (n == 1) next
				for (i = 1; i <= NF; i++) {
					if ($i == "fps,") fps += $(i - 1)
					if ($i == "frame" || $i == "draw" || $i == "particles") { split($(i + 1), v, "/"); sum[$i] += v[1] }
				}
				w++
			}
			/^particle-stats:/ {
				for (i = 1; i <= NF; i++) {
					if ($i == "all" || $i == "shaded" || $i == "shaded-count") { split($(i + 1), v, "/"); ps[$i] += v[1]; pn[$i]++ }
				}
			}
			END {
				if (w == 0) { print "  no frame-stats windows after the first (too short a run?)"; exit }
				printf "  %d windows: %.1f fps, frame %.2f ms, draw %.2f ms, particles (CPU) %.2f ms\n", w, fps / w, sum["frame"] / w, sum["draw"] / w, sum["particles"] / w
				if (pn["all"] > 0)
					printf "  overdraw (screens) mean: all %.2f, shaded %.2f; shaded particles %.0f\n", ps["all"] / pn["all"], ps["shaded"] / pn["shaded"], ps["shaded-count"] / pn["shaded-count"]
			}' "$log" | tee -a "$summary"
	done
fi
echo "particle-measure: $summary"
