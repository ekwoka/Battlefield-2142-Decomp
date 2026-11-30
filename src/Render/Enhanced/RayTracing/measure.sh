#!/usr/bin/env bash
# Measures RTAO on this machine's GPU (Metal on a Mac, Vulkan on Linux and
# Windows) and writes everything to rt-measure-<host>/, with summary.txt to
# send back. On the PR's branch, from anywhere in the repository:
#
#   git fetch origin && git switch feature/enhanced-raytracing && git pull --ff-only
#   bash src/Render/Enhanced/RayTracing/measure.sh
#   bash src/Render/Enhanced/RayTracing/measure.sh --game "$PWD/source/Battlefield 2142" --demo cerbere
#
# On Windows: a Bash (Git Bash or MSYS2) with the native CMake, Ninja and
# compiler on its PATH, not WSL, whose GPU path isn't the game's.
#
# 1. rtbench --gpu, 1920x1080, 1 and 4 rays a pixel: the game's GTAO pass,
#    then each RTAO mode (exact, exact BMA, camera-ray BMA and its
#    approximate form, exact and exact BMA with the denoiser, and the
#    denoiser with the adaptive history: adapt, adapt/2, and with it by
#    the motion vectors: mv, mv/2), each timed
#    by its fence, the time over GTAO's, SSIM against 64 rays, and the AO as
#    PNGs. A mode that didn't run as named (BMA or the denoiser fell back to
#    plain RTAO) or whose submit failed shows INVALID and fails the run.
#    Rows ending /2 run at half size (960x540 at 1080p) and include the
#    downsample and the bilateral upsample to the full size in their time;
#    their SSIM is measured after the upsample. No game files needed.
#    With 1 ray it then runs --motion 1: GTAO, RTAO and its denoiser at full
#    and half size over 48 moving frames (still, panning 3 and 15 cm a
#    frame, turning 3 degrees a frame, a cut), SSIM against 64 rays of each
#    sampled frame, and the flicker (a surface's AO change between frames).
#    Slow: the G-buffer and the reference are made per frame.
# 2. rtbench --dynamic 1 --gpu 1 and --skinned 1 --gpu 1, at the same size
#    and at half of it each way (the half grid's: 1280x720 for 2560x1440),
#    1 ray: tanks (10 to 200) and then soldiers (16, 32, 64, 128) moving
#    over the city block for 60 frames; per count the CPU's time to place
#    them (the TLAS refit; for soldiers their boxes from the bones), the
#    bytes a frame, the GPU's time for each frame's update (for soldiers
#    with the skinning and the BLAS refit, rt_skin.comp) and exact RTAO's
#    with them and without, and for soldiers how many pixels' AO differ
#    from the CPU's (0 expected). No game files needed.
# 3. With --game and --demo: the game plays the demo with GTAO, RTAO, RTAO
#    with exact BMA, RTAO with 4 rays, RTAO at half size and RTAO at half
#    size with the adaptive history (enhanced.rtaoHistory 1), and with it
#    by the motion vectors (enhanced.rtaoMotion 1), and that with the
#    vehicles and soldiers in the trace (enhanced.rtaoDynamic 1,
#    enhanced.rtaoSkinned 1), and that with the local history against
#    ghosts (enhanced.rtaoGhost 1), --seconds
#    each, and the frame time from BF2142_FRAME_STATS. The demo and its camera file come from
#    the README's Demos section (--simulate ... --record-demo <name>).
#    The game presents with vsync, so a frame shorter than the refresh
#    interval shows as the refresh interval: a difference shows only where
#    a mode takes longer than that. With --no-vsync it presents without
#    (BF2142_NO_VSYNC: immediate, else mailbox; its log says which), so
#    each mode's own frame time shows.
#
# Options: --size WxH (1920x1080), --samples N (40), --seconds N (90),
# --no-vsync, --mod <path> (the game's +modPath, for a demo recorded under a
# mod), --game-only (the demo runs alone, without rtbench).
set -u -o pipefail

GAME="${BF2142_GAME_DIR:-}"
DEMO=""
SIZE="1920x1080"
SAMPLES=40
RUN_SECONDS=90
VSYNC="on"
MOD=""
GAME_ONLY=0
while [ $# -gt 0 ]; do
	case "$1" in
	--game) GAME="$2"; shift 2 ;;
	--demo) DEMO="$2"; shift 2 ;;
	--size) SIZE="$2"; shift 2 ;;
	--samples) SAMPLES="$2"; shift 2 ;;
	--seconds) RUN_SECONDS="$2"; shift 2 ;;
	--no-vsync) VSYNC="off"; shift ;;
	--mod) MOD="$2"; shift 2 ;;
	--game-only) GAME_ONLY=1; shift ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
done
WIDTH="${SIZE%x*}"
# The game's folder as given, before the cd below.
if [ -n "$GAME" ]; then GAME="$(cd "$GAME" && pwd)" || exit 1; fi
if [ "$GAME_ONLY" -eq 1 ] && { [ -z "$GAME" ] || [ -z "$DEMO" ]; }; then
	echo "--game-only needs --game and --demo" >&2
	exit 2
fi
HEIGHT="${SIZE#*x}"

cd "$(git rev-parse --show-toplevel)" || exit 1
OUT="rt-measure-$(hostname -s 2>/dev/null || hostname)"
mkdir -p "$OUT"
SUMMARY="$OUT/summary.txt"
BUILD=build/release

TARGETS="rtbench"
if [ -n "$GAME" ] && [ -n "$DEMO" ]; then TARGETS="rtbench bf2142"; fi
if [ "$GAME_ONLY" -eq 1 ]; then TARGETS="bf2142"; fi
[ -f "$BUILD/build.ninja" ] || cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit 1
# shellcheck disable=SC2086
ninja -C "$BUILD" $TARGETS || exit 1

BRANCH="$(git rev-parse --abbrev-ref HEAD)"
if [ "$BRANCH" != "feature/enhanced-raytracing" ]; then
	echo "note: on branch $BRANCH, not feature/enhanced-raytracing" >&2
fi
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
	echo "note: the working tree has local changes; the summary names the commit only" >&2
fi
FAILED=0

{
	echo "# RTAO measurement, $(date '+%Y-%m-%d %H:%M'), $BRANCH at $(git rev-parse --short HEAD)"
	uname -srm
	if command -v sw_vers >/dev/null 2>&1; then
		sw_vers -productVersion
		sysctl -n machdep.cpu.brand_string 2>/dev/null
	fi
	if command -v nvidia-smi >/dev/null 2>&1; then
		nvidia-smi --query-gpu=name,driver_version --format=csv,noheader
	fi
	echo
} >"$SUMMARY"

if [ "$GAME_ONLY" -eq 0 ]; then
for rays in 1 4; do
	echo "== rtbench --gpu, ${WIDTH}x${HEIGHT}, $rays ray(s)"
	mkdir -p "$OUT/rays$rays"
	motion=0
	[ "$rays" -eq 1 ] && motion=1
	if "$BUILD/src/Render/rtbench" --gpu 1 --width "$WIDTH" --height "$HEIGHT" --rays "$rays" --samples "$SAMPLES" \
		--motion "$motion" --out "$OUT/rays$rays" 2>&1 | tee "$OUT/rtbench-${rays}ray.txt"; then
		result="ok"
	else
		result="FAILED (exit status $?): a mode is INVALID or the GPU refused something, see below"
		FAILED=1
	fi
	{
		echo "## rtbench --gpu, ${WIDTH}x${HEIGHT}, $rays ray(s) a pixel, $SAMPLES samples: $result"
		grep -v '^[[:space:]]*$' "$OUT/rtbench-${rays}ray.txt"
		echo
	} >>"$SUMMARY"
done

# The full size, then half of it each way: the size the half grid traces at
# (enhanced.rtaoResolutionScale 0.5, the setting the game is meant to use).
for size in "${WIDTH}x${HEIGHT}" "$((WIDTH / 2))x$((HEIGHT / 2))"; do
	w=${size%x*}
	h=${size#*x}
	for what in dynamic skinned; do
		echo "== rtbench --$what 1 --gpu 1, ${size}"
		mkdir -p "$OUT/$what-$size"
		if "$BUILD/src/Render/rtbench" --"$what" 1 --gpu 1 --width "$w" --height "$h" --rays 1 --frames 1 \
			--samples "$SAMPLES" --out "$OUT/$what-$size" 2>&1 | tee "$OUT/rtbench-$what-$size.txt"; then
			result="ok"
		else
			result="FAILED (exit status $?), see below"
			FAILED=1
		fi
		{
			echo "## rtbench --$what 1 --gpu 1, ${size}, 1 ray a pixel: $result"
			grep -v '^[[:space:]]*$' "$OUT/rtbench-$what-$size.txt"
			echo
		} >>"$SUMMARY"
	done
done

# The soldiers traced on coarser LODs (enhanced.rtaoSkinnedLod), at the half size.
size="$((WIDTH / 2))x$((HEIGHT / 2))"
for lod in 1 2; do
	echo "== rtbench --skinned 1 --gpu 1 --lod $lod, ${size}"
	mkdir -p "$OUT/skinned-lod$lod-$size"
	if "$BUILD/src/Render/rtbench" --skinned 1 --gpu 1 --lod "$lod" --width "$((WIDTH / 2))" --height "$((HEIGHT / 2))" \
		--rays 1 --frames 1 --samples "$SAMPLES" --out "$OUT/skinned-lod$lod-$size" 2>&1 |
		tee "$OUT/rtbench-skinned-lod$lod-$size.txt"; then
		result="ok"
	else
		result="FAILED (exit status $?), see below"
		FAILED=1
	fi
	{
		echo "## rtbench --skinned 1 --gpu 1 --lod $lod, ${size}, 1 ray a pixel: $result"
		grep -v '^[[:space:]]*$' "$OUT/rtbench-skinned-lod$lod-$size.txt"
		echo
	} >>"$SUMMARY"
done
fi

if [ -n "$GAME" ] && [ -n "$DEMO" ]; then
	modArgs=()
	if [ -n "$MOD" ]; then modArgs=(+modPath "$MOD"); fi
	CAMERA="Demos/$DEMO-def.bf2142cam"
	[ -f "$CAMERA" ] || CAMERA="Demos/$DEMO.bf2142demo-def.bf2142cam"
	if [ ! -f "$CAMERA" ]; then
		echo "no camera file for demo $DEMO in ./Demos; record one as the README's Demos section says" >&2
		exit 1
	fi
	{
		echo "## In game: demo $DEMO${MOD:+ ($MOD)}, $RUN_SECONDS s each, first 10 s left out (vsync $VSYNC)"
		printf '%-16s %8s %12s %12s\n' "mode" "fps" "frame mean" "frame p95"
	} >>"$SUMMARY"
	# enhanced.rtao 1 alone brings the preset (the last mode); the others start
	# from the plain RTAO (full size, camera history, the static scene) and add.
	plain="+enhanced.rtao 1 +enhanced.rtaoResolutionScale 1 +enhanced.rtaoHistory 0 +enhanced.rtaoMotion 0 +enhanced.rtaoGhost 0"
	plain="$plain +enhanced.rtaoDynamic 0 +enhanced.rtaoSkinned 0 +enhanced.rtaoSkinnedLod 0 +enhanced.rtaoCull 0"
	half="$plain +enhanced.rtaoResolutionScale 0.5"
	moving="$half +enhanced.rtaoHistory 1 +enhanced.rtaoMotion 1 +enhanced.rtaoDynamic 1 +enhanced.rtaoSkinned 1"
	for mode in gtao rtao rtao-bma rtao-4rays rtao-half rtao-half-adapt rtao-half-mv rtao-half-moving rtao-half-lod rtao-half-ghost rtao-preset gtao-end; do
		case "$mode" in
		gtao | gtao-end) opts="+enhanced.rtao 0" ;; # gtao-end: the drift over the session
		rtao) opts="$plain" ;;
		rtao-bma) opts="$plain +enhanced.rtaoBma 1" ;;
		rtao-4rays) opts="$plain +enhanced.rtaoRays 4" ;;
		rtao-half) opts="$half" ;;
		rtao-half-adapt) opts="$half +enhanced.rtaoHistory 1" ;;
		rtao-half-mv) opts="$half +enhanced.rtaoHistory 1 +enhanced.rtaoMotion 1" ;;
		rtao-half-moving) opts="$moving" ;;
		rtao-half-lod) opts="$moving +enhanced.rtaoCull 1 +enhanced.rtaoSkinnedLod 1" ;;
		rtao-half-ghost) opts="$moving +enhanced.rtaoGhost 1" ;;
		rtao-preset) opts="+enhanced.rtao 1" ;; # every setting at its default
		esac
		echo "== game, $mode, $RUN_SECONDS s"
		log="$OUT/game-$mode.txt"
		# shellcheck disable=SC2086
		no_vsync=""
		[ "$VSYNC" = off ] && no_vsync=1
		BF2142_NO_VSYNC="$no_vsync" BF2142_FRAME_STATS=10 "$BUILD/src/Main/bf2142" --game "$GAME" --demo "$DEMO" --demo-camera "$CAMERA" \
			${modArgs[@]+"${modArgs[@]}"} +enhanced.enabled 1 +enhanced.ssao 1 $opts >"$log" 2>&1 &
		pid=$!
		waited=0
		while [ "$waited" -lt "$RUN_SECONDS" ] && kill -0 "$pid" 2>/dev/null; do
			sleep 1
			waited=$((waited + 1))
		done
		kill "$pid" 2>/dev/null
		wait "$pid" 2>/dev/null
		# frame-stats: 10.0 s, 1200 frames, 120.0 fps, 0 over 50 ms; ms mean/p95/max: frame 8.33/8.50/9.1 ...
		grep '^frame-stats:' "$log" | awk -v mode="$mode" '
			NR > 1 {
				fps += $6
				for (i = 1; i <= NF; ++i) if ($i == "frame") { split($(i + 1), f, "/"); mean += f[1]; if (f[2] > p95) p95 = f[2]; break }
				n++
			}
			END {
				if (n) printf "%-16s %8.1f %9.2f ms %9.2f ms\n", mode, fps / n, mean / n, p95
				else printf "%-16s %8s\n", mode, "no stats (see the log)"
			}' >>"$SUMMARY"
		# A demo plays on even without its level's files: an empty world, and
		# an empty RTAO scene, where RTAO draws GTAO instead. Not a measurement.
		if grep -q '^run Levels/.*Could not open file' "$log"; then
			echo "the demo's level wasn't found under $GAME (see $log): an empty world, so no figures; stopped" | tee -a "$SUMMARY" >&2
			FAILED=1
			break
		fi
		if grep -q '^enhanced\.rtao: 0 static instances.*terrain 0x0' "$log"; then
			echo "  $mode: RTAO's scene was empty (GTAO drawn, or only the moving objects' room traced; see $log)" >>"$SUMMARY"
			FAILED=1
		fi
	done
	echo >>"$SUMMARY"
fi

echo
cat "$SUMMARY"
echo "Everything is in $OUT/. Send back $SUMMARY (and the PNGs if something looks wrong)."
if [ "$FAILED" -ne 0 ]; then
	echo "Some benchmark runs failed: their figures aren't valid (see the summary)." >&2
	exit 1
fi
