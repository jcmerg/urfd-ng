#!/bin/bash
# Makes the speech samples of the e2e suite from freely licensed recordings (sources and
# licences: LICENSE). The generated .raw/.wav files are in the repository; run this only to
# make them again or to check where they come from.
#
#   fixtures/make.sh [<work dir>]
#
# Needs curl, sha256sum or shasum, ffmpeg (decodes FLAC/MP3 and resamples to 8 kHz) and
# python3 (make.py, standard library only). Downloads into <work dir> (default a temporary
# directory, removed at the end; a given one is kept and reused): LibriSpeech test-clean
# (346 MB, two utterances are used) and three Common Voice clips (byte ranges of a tar).
# Every download is checked against its sha256 below. Another ffmpeg version may resample
# a few samples differently; the levels and lengths stay.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)

LS_URL=https://www.openslr.org/resources/12/test-clean.tar.gz
LS_SHA=39fde525e59672dc6d1551919b1478f724438a95aa55f874b576be21967e6c23
# <fixture> <utterance> <sha256 of its .flac>
LS_UTTS="en_male 7729-102255-0024 344fd1f676d621b069cfb96192666c3e46b4c99c59be1ab6b7f139c1d90a1aab
en_female 4992-41806-0011 d64c646b57ab54275bfc75ced73356fbdd7f5cd91a3689c439cff669e82ce7a6"

# Common Voice 17.0 German, test split, as mirrored on Hugging Face (one pinned revision);
# the clips are byte ranges of the tar: <clip> <offset> <size> <sha256>
CV_URL=https://huggingface.co/datasets/fsicoli/common_voice_17_0/resolve/8262c16bf297c87a9cd88c51997c4758ed7a8ba2/audio/de/test/de_test_0.tar
CV_CLIPS="common_voice_de_17868905 34788352 36333 d30e8b9b9723840b62171e935c4c990c35b2b3396c5df9ad07e660b4be22fd28
common_voice_de_17868906 34825216 26925 b3fc4d7473bd451862a0e5b02871ee52107618086bd7544a76cba6920c4bd63f
common_voice_de_17868903 34759680 28077 ecbeae7c5c99dc595cef110af66ba3406fae7b74461cd5c90f3f3a8568258d93"

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
check() {  # <file> <sha256>
    local got; got=$(sha256 "$1")
    [ "$got" = "$2" ] || { echo "make.sh: $1: sha256 $got, expected $2" >&2; exit 1; }
}
decode() {  # <in> <out.f32>: mono, 8 kHz, float32
    ffmpeg -nostdin -loglevel error -y -i "$1" -ac 1 -ar 8000 -f f32le "$2"
}

if [ $# -ge 1 ]; then
    work=$1; mkdir -p "$work"
else
    work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
fi
cd "$work"

[ -f test-clean.tar.gz ] || curl -fsSL --retry 3 -o test-clean.tar.gz "$LS_URL"
check test-clean.tar.gz "$LS_SHA"
echo "$LS_UTTS" | while read -r name utt sha; do
    spk=${utt%%-*}; ch=${utt#*-}; ch=${ch%%-*}
    member=LibriSpeech/test-clean/$spk/$ch/$utt.flac
    tar xzf test-clean.tar.gz "$member"
    check "$member" "$sha"
    decode "$member" "$name.f32"
    python3 -I "$here/make.py" speech "$here/$name" "$name.f32"
done

pieces=()
while read -r clip off size sha; do
    [ -f "$clip.mp3" ] || curl -fsSL --retry 3 -r "$off-$((off + size - 1))" -o "$clip.mp3" "$CV_URL"
    check "$clip.mp3" "$sha"
    decode "$clip.mp3" "$clip.f32"
    pieces+=("$clip.f32")
done <<EOF
$CV_CLIPS
EOF
python3 -I "$here/make.py" speech "$here/de_female" "${pieces[@]}"

python3 -I "$here/make.py" tone "$here/tone1k_-20dBFS"
