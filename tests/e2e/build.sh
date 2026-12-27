#!/bin/bash
# Builds the urfd, tcd and runner images from a urfd-ng checkout (default: the one this
# directory lives in; any other, e.g. a git worktree with fixes, as the first argument):
#   ./build.sh [<urfd-ng dir>] [<tag>] [asan]
# default tag latest. Use the tag with E2E_TAG=<tag> ./stack.sh up ...
#
# Plugins checked out in the checkout are built into the images: every plugins/<name>/
# with a Makefile into the urfd image, every tcd/plugins/<name>/ with a Makefile into
# the tcd image (both directories are git ignored, see plugins/README.md and
# tcd/plugins/README.md).
#
# The images build from a clean copy of the checkout: no objects, shared objects, archives
# or build/ and install/ trees, so a plugin or library built on the host (e.g. macOS) is
# built again for Linux instead of being copied into the image.
#
# urfd and tcd (then tcd-fake and the runner, which takes tcd's codec plugins) build at the same time, each with a third of
# JOBS (the compiler jobs of the whole build, default 6: more runs Docker Desktop out of
# memory); their output goes to out/logs/build-<image>.log.
# E2E_GROUPS="<group> ...": only the images these groups use (run_all.sh sets it): tcd-fake
# for ambe, ambemany, ambe3000, multiref and private, the OpenBridge peers for obp, and the
# E2E_IMAGE of a plugin group (lib/discover.sh): urfd-e2e-<group>:<tag>, built from the plugin's tests/e2e
# with that Dockerfile on top of the tcd image (build arg TCD_IMAGE).
set -e
cd "$(dirname "$0")"
E2E=$(pwd)
SRC=$(cd "${1:-${URFD_NG:-$E2E/../..}}" && pwd)
. lib/discover.sh
URFD_NG=$SRC e2e_discover
TAG=${2:-latest}
SUF=""; [ "$3" = asan ] && SUF="-asan"
JOBS=${JOBS:-6}
EACH=$((JOBS / 3)); [ $EACH -ge 1 ] || EACH=1
# whether E2E_GROUPS (unset: every group) has one of the groups given
wants() {
    [ -n "$E2E_GROUPS" ] || return 0
    local g; for g in "$@"; do case " $E2E_GROUPS " in *" $g "*) return 0;; esac; done
    return 1
}

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/urfd-e2e-src.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT
CLEAN=(--exclude .git --exclude '*.o' --exclude '*.d' --exclude '*.so' --exclude '*.a'
       --exclude 'build/' --exclude 'install/' --exclude /tests/e2e/out/ --exclude node_modules/)
rsync -a "${CLEAN[@]}" "$SRC/" "$STAGE/"

mkdir -p out/logs
# one image, its output in out/logs/build-<name>.log; false when it failed
image() {
    local name=$1 t0=$SECONDS; shift
    if docker build --progress=plain "$@" > "out/logs/build-$name.log" 2>&1; then
        echo "build.sh: $name built in $((SECONDS - t0)) s"
    else
        echo "build.sh: $name FAILED, out/logs/build-$name.log:" >&2
        tail -30 "out/logs/build-$name.log" >&2
        return 1
    fi
}
image urfd -t urfd-e2e$SUF:$TAG -f "$E2E/docker/Dockerfile.urfd$SUF" --build-arg JOBS=$EACH --build-context optfiles="$STAGE/docker" "$STAGE" &
p_urfd=$!
(
    image tcd -t urfd-e2e-tcd$SUF:$TAG -f "$E2E/docker/Dockerfile.tcd$SUF" --build-arg JOBS=$EACH "$STAGE" || exit 1
    # the runner takes the codec plugins from the tcd image (its vocoder loads one)
    image runner -t urfd-e2e-runner:$TAG -f "$E2E/docker/Dockerfile.runner" --build-arg TCD_IMAGE=urfd-e2e-tcd$SUF:$TAG \
        --build-context urfdng="$STAGE" "$E2E" &
    p_runner=$!
    # tcd with a pretend AMBE stick, for the ambe groups (tools/ambe_stack.sh), multiref and private
    if [ -z "$SUF" ] && wants ambe ambemany ambe3000 multiref private; then
        image tcd-fake -t tcd-fake:$TAG --build-arg TAG=$TAG -f "$E2E/docker/Dockerfile.tcd-fake" "$E2E/tools" || { wait $p_runner; exit 1; }
    fi
    wait $p_runner
) &
p_tcd=$!
rc=0
for p in $p_urfd $p_tcd; do wait $p || rc=1; done
[ $rc -eq 0 ] || exit 1
# the real OpenBridge peers of the obp group (pinned upstream commits, tools/obp_peers.sh)
if [ -z "$SUF" ] && wants obp; then tools/obp_peers.sh build "$TAG"; fi
# the extra images of the plugin groups
if [ -z "$SUF" ]; then
    for g in ${E2E_PLUGIN_GROUPS[@]+"${E2E_PLUGIN_GROUPS[@]}"}; do
        f=$(e2e_group IMAGE "$g")
        if [ -n "$f" ] && wants "$g"; then
            image "$g" -t "urfd-e2e-$g:$TAG" -f "$(e2e_group DIR "$g")/$f" --build-arg TCD_IMAGE=urfd-e2e-tcd:$TAG "$(e2e_group DIR "$g")"
        fi
    done
fi
