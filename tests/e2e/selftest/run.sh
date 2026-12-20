#!/bin/bash
# Self test of the plugin discovery (lib/discover.sh, run_all.sh --list, stack.sh --dry-run)
# against the fixture plugins in selftest/plugins/ (E2E_PLUGIN_DIRS points discovery there):
#   selftest/run.sh        "ok <case>" / "FAIL <case>" per case, 1 when one failed
cd "$(dirname "$0")/.."
P=$(pwd)/selftest/plugins
fails=0
ok()   { echo "ok $1"; }
fail() { echo "FAIL $1: $2"; fails=$((fails + 1)); }

# list_includes_plugin_group: good/ declares selfgood, --list shows it with its dir
out=$(E2E_PLUGIN_DIRS="$P/good" ./run_all.sh --list 2>&1); rc=$?
if [ $rc -eq 0 ] && printf '%s\n' "$out" | grep -qx "selfgood	$P/good/tests/e2e" &&
   printf '%s\n' "$out" | grep -qx "svx	core"; then
    ok list_includes_plugin_group
else
    fail list_includes_plugin_group "rc $rc: $out"
fi

# no_conf: a plugin without e2e.conf is ignored: no output, exit 0
out=$(E2E_PLUGIN_DIRS="$P/no_conf" bash -c '. lib/discover.sh && e2e_discover && echo "groups:${E2E_PLUGIN_GROUPS[*]}"' 2>&1); rc=$?
if [ $rc -eq 0 ] && [ "$out" = "groups:" ]; then ok no_conf; else fail no_conf "rc $rc: $out"; fi

# broken_conf: exit 1, the message names the conf
out=$(E2E_PLUGIN_DIRS="$P/broken_conf" ./run_all.sh --list 2>&1); rc=$?
if [ $rc -eq 1 ] && printf '%s\n' "$out" | grep -qF "$P/broken_conf/tests/e2e/e2e.conf"; then
    ok broken_conf
else
    fail broken_conf "rc $rc: $out"
fi

# group_clash: exit 1, the message names both dirs
out=$(E2E_PLUGIN_DIRS="$P/clash_a:$P/clash_b" ./run_all.sh --list 2>&1); rc=$?
if [ $rc -eq 1 ] && printf '%s\n' "$out" | grep -qF "$P/clash_a/tests/e2e" &&
   printf '%s\n' "$out" | grep -qF "$P/clash_b/tests/e2e"; then
    ok group_clash
else
    fail group_clash "rc $rc: $out"
fi

# env_isolation: the caller's E2E_* (run_all.sh exports E2E_GROUPS to build.sh) do not leak into
# an e2e.conf that does not set them
out=$(E2E_GROUPS="dstar svx" E2E_AFFECTS=leak E2E_CODEC_AMBE=1 E2E_FILES_x=leak E2E_PLUGIN_DIRS="$P/bare" \
      bash -c '. lib/discover.sh && e2e_discover && echo "groups:${E2E_PLUGIN_GROUPS[*]}|$(e2e_plugin AFFECTS bare)|${E2E_CODECS[*]}"' 2>&1); rc=$?
if [ $rc -eq 0 ] && [ "$out" = "groups:||" ]; then ok env_isolation; else fail env_isolation "rc $rc: $out"; fi

# codec_order: E2E_CODEC_AMBE=1 plugins alphabetical, or the order of E2E_CODEC; dashes in group names
codecs() {
    E2E_PLUGIN_DIRS="$P/b_codec:$P/a_codec" bash -c '. lib/discover.sh && e2e_discover &&
        echo "${E2E_CODECS[*]}|$(e2e_group FILES a-codec)"' 2>&1
}
o1=$(codecs); o2=$(E2E_CODEC="b_codec a_codec" codecs); o3=$(E2E_CODEC="nosuch" codecs); rc3=$?
if [ "$o1" = "a_codec b_codec|test_a.py" ] && [ "$o2" = "b_codec a_codec|test_a.py" ] && [ $rc3 -eq 1 ]; then
    ok codec_order
else
    fail codec_order "default '$o1', E2E_CODEC '$o2', unknown rc $rc3 '$o3'"
fi

# codec_group_skip: E2E_CODEC leaves a_codec out: --list marks its group, run_all.sh skips it
# with one line (nothing else to run: no build, no stack), stack.sh leaves its overlay out
l=$(E2E_CODEC=b_codec E2E_PLUGIN_DIRS="$P/b_codec:$P/a_codec" ./run_all.sh --list 2>&1)
r=$(E2E_CODEC=b_codec E2E_PLUGIN_DIRS="$P/b_codec:$P/a_codec" ./run_all.sh a-codec 2>&1); rc=$?
if printf '%s\n' "$l" | grep -qx "a-codec	$P/a_codec/tests/e2e	left out: codec plugin a_codec is not in E2E_CODEC" &&
   printf '%s\n' "$l" | grep -qx "b-codec	$P/b_codec/tests/e2e" && [ $rc -eq 0 ] &&
   [ "$r" = "skip a-codec: codec plugin a_codec is not in E2E_CODEC
no group to run" ]; then
    ok codec_group_skip
else
    fail codec_group_skip "list '$l' run rc $rc '$r'"
fi

# overlay_order: codec plugins (tcd-a: appends in order, the other lines reversed so the first
# plugin's CodecDStar wins; tcd-b the other way round), the other plugins' base overlays
# alphabetical, the group's own overlay last; the override mounts every plugin
out=$(E2E_PLUGIN_DIRS="$P/good:$P/extra:$P/b_codec:$P/a_codec" E2E_GROUP=selfgood \
      ./stack.sh --dry-run up selftest 99 2>&1); rc=$?
want="overlay a_codec/overlay/base/tcd-a/tcd.ini (+)
overlay b_codec/overlay/base/tcd-a/tcd.ini (+)
overlay b_codec/overlay/base/tcd-a/tcd.ini (=)
overlay a_codec/overlay/base/tcd-a/tcd.ini (=)
overlay b_codec/overlay/base/tcd-b/tcd.ini (+)
overlay a_codec/overlay/base/tcd-b/tcd.ini (+)
overlay a_codec/overlay/base/tcd-b/tcd.ini (=)
overlay b_codec/overlay/base/tcd-b/tcd.ini (=)
overlay extra/overlay/base/urfd-a/extra.ini
overlay extra/overlay/base/urfd-a/urfd.ini
overlay good/overlay/base/urfd-a/urfd.ini
overlay good/overlay/selfgood/urfd-a/urfd.ini"
got=$(printf '%s\n' "$out" | grep '^overlay ')
cfg=out/stacks/selftest/config
marks=$(grep '^Mark' "$cfg/urfd-a/urfd.ini" 2>/dev/null | tr '\n' ' ')
tcda=$(grep '^CodecPlugin.*_codec' "$cfg/tcd-a/tcd.ini" 2>/dev/null | tr '\n' ' ')
tcdb=$(grep '^CodecPlugin.*_codec' "$cfg/tcd-b/tcd.ini" 2>/dev/null | tr '\n' ' ')
leada=$(grep '^CodecDStar' "$cfg/tcd-a/tcd.ini" 2>/dev/null | tr '\n' ' ')
leadb=$(grep '^CodecDStar' "$cfg/tcd-b/tcd.ini" 2>/dev/null | tr '\n' ' ')
ovr=out/stacks/selftest/compose.override.yml
if [ $rc -eq 0 ] && [ "$got" = "$want" ] &&
   [ "$marks" = "Mark = extra-base Mark = good-base Mark = good-group " ] &&
   [ "$tcda" = "CodecPlugin = /usr/local/lib/tcd/a_codec.so CodecPlugin = /usr/local/lib/tcd/b_codec.so " ] &&
   [ "$tcdb" = "CodecPlugin = /usr/local/lib/tcd/b_codec.so CodecPlugin = /usr/local/lib/tcd/a_codec.so " ] &&
   [ "$leada" = "CodecDStar = a_codec " ] && [ "$leadb" = "CodecDStar = b_codec " ] &&
   grep -qF "$P/good/tests/e2e:/e2e/plugins/good:ro" "$ovr" 2>/dev/null &&
   grep -qF "PYTHONPATH=/e2e/lib:/e2e/plugins/good/clients" "$ovr" 2>/dev/null &&
   grep -q '172\.30\.99\.' "$cfg/urfd-a/urfd.ini" 2>/dev/null &&
   [ "$(cat "$cfg/urfd-a/extra.ini" 2>/dev/null | tr '\n' ' ')" = "[Extra] Key = one " ]; then
    ok overlay_order
else
    fail overlay_order "rc $rc: $out | marks '$marks' | tcd-a '$tcda' $leada| tcd-b '$tcdb' $leadb"
fi
command rm -rf out/stacks/selftest

# codec_group_lead: a codec plugin's own group runs with that plugin first (tcd-a leads with it,
# the runner's vocoder), the others in their order; a core group keeps the default order
lead() {   # <group>
    E2E_PLUGIN_DIRS="$P/b_codec:$P/a_codec:$P/good" E2E_GROUP=$1 ./stack.sh --dry-run up selftest 99 >/dev/null 2>&1 || echo "rc $?"
    grep -E 'E2E_CODECS=|VOCODER_PLUGIN=' out/stacks/selftest/compose.override.yml 2>/dev/null | sed 's/^ *- //' | tr '\n' ' '
    grep '^CodecDStar' out/stacks/selftest/config/tcd-a/tcd.ini 2>/dev/null
}
# (also over an explicit E2E_CODEC order; a group of a plugin that is no codec plugin keeps it)
lb=$(lead b-codec); la=$(lead a-codec); lc=$(lead dmr); lg=$(lead selfgood)
le=$(E2E_CODEC="a_codec b_codec" lead b-codec); lf=$(E2E_CODEC="b_codec a_codec" lead a-codec)
lh=$(E2E_CODEC="b_codec a_codec" lead selfgood)
if [ "$lb" = "E2E_CODECS=b_codec a_codec VOCODER_PLUGIN=/usr/local/lib/tcd/b_codec.so CodecDStar = b_codec" ] &&
   [ "$la" = "E2E_CODECS=a_codec b_codec VOCODER_PLUGIN=/usr/local/lib/tcd/a_codec.so CodecDStar = a_codec" ] &&
   [ "$lc" = "$la" ] && [ "$lg" = "$la" ] && [ "$le" = "$lb" ] && [ "$lf" = "$la" ] && [ "$lh" = "$lb" ]; then
    ok codec_group_lead
else
    fail codec_group_lead "b-codec '$lb' a-codec '$la' dmr '$lc' selfgood '$lg' E2E_CODEC: b-codec '$le' a-codec '$lf' selfgood '$lh'"
fi
command rm -rf out/stacks/selftest

# matrix_clients: a plugin's E2E_MATRIX_CLIENT reaches the runner as E2E_MATRIX_CLIENTS (stack.sh) and
# lib/plugins.py loads it; without one the list is empty
out=$(E2E_PLUGIN_DIRS="$P/matrix:$P/good" E2E_GROUP=selfgood ./stack.sh --dry-run up selftest 99 2>&1); rc=$?
ovr=out/stacks/selftest/compose.override.yml
env=$(grep -o 'E2E_MATRIX_CLIENTS=.*' "$ovr" 2>/dev/null)
got=$(E2E_MATRIX_CLIENTS="selfclient:SelfClient@matrix" PYTHONPATH="$P/matrix/tests/e2e/clients:lib" python3 -c \
      'import plugins; print([(p, c.__name__, c.IPV4_ONLY) for p, c in plugins.matrix_clients()])' 2>&1)
none=$(PYTHONPATH=lib python3 -c 'import plugins; print(plugins.matrix_clients())' 2>&1)
if [ $rc -eq 0 ] && [ "$env" = "E2E_MATRIX_CLIENTS=selfclient:SelfClient@matrix" ] &&
   [ "$got" = "[('selfproto', 'SelfClient', True)]" ] && [ "$none" = "[]" ]; then
    ok matrix_clients
else
    fail matrix_clients "rc $rc env '$env' got '$got' none '$none'"
fi
command rm -rf out/stacks/selftest

# affected: a change matching a plugin's E2E_AFFECTS selects its groups
t=$(mktemp -d "${TMPDIR:-/tmp}/e2e-selftest.XXXXXX")
( cd "$t" && git init -q -b main && mkdir reflector && echo a > reflector/SelfGood.cpp && echo a > README.md &&
  git add . && git -c user.name=t -c user.email=t@example.org commit -qm a && echo b >> reflector/SelfGood.cpp ) >/dev/null 2>&1
out=$(E2E_PLUGIN_DIRS="$P/good:$P/a_codec" tools/affected_groups.sh main "$t" 2>&1)
case " $out " in *" selfgood "*) case " $out " in *" a-codec "*) fail affected "$out";; *) ok affected;; esac;; *) fail affected "$out";; esac
command rm -rf "$t"

[ $fails -eq 0 ] || exit 1
