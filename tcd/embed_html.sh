#!/bin/bash
# Convert monitor.html to a C const char array for embedding
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"
INPUT="monitor.html"
OUTPUT="monitor_html.cpp"
# written to a temporary file first: a run that fails leaves no half file that
# make would take as up to date
TMP="$OUTPUT.tmp"
trap 'rm -f "$TMP" "$TMP.b64" "$TMP.html"' EXIT

echo "// Auto-generated from monitor.html — do not edit" > "$TMP"
echo "#include <cstddef>" >> "$TMP"
echo "" >> "$TMP"
# the dashboard's Saira font goes in as a data URI, so the page needs nothing from outside
FONT="../dashboard/fonts/saira-latin.woff2"
# (in a file: awk reads it, so no shell string of that size is copied around)
: > "$TMP.b64"
if [ -f "$FONT" ]; then
    base64 < "$FONT" | tr -d '\n' > "$TMP.b64"
else
    echo "embed_html.sh: $FONT is missing, the monitor page falls back to other fonts" >&2
fi
# the urfd version of the same checkout names the GitHub release this tcd came with
VERSION_H="${URFD_DIR:-../reflector}/Version.h"
URFD_VER=""
if [ -f "$VERSION_H" ]; then
    URFD_VER=$(awk '/#define URFD_VERSION_(MAJOR|MINOR|REVISION)/ { v = v (v == "" ? "" : ".") $3 } END { print v }' "$VERSION_H")
else
    echo "embed_html.sh: $VERSION_H is missing, the monitor page links to the repository" >&2
fi
# the two placeholders are replaced line by line (a shell ${//} on the whole page takes minutes in bash 3.2)
awk -v ver="$URFD_VER" -v b64file="$TMP.b64" '
function rep(s, pat, with,    out, i) {
    out = ""
    while ((i = index(s, pat)) > 0) { out = out substr(s, 1, i - 1) with; s = substr(s, i + length(pat)) }
    return out s
}
BEGIN { getline b64 < b64file }
{ print rep(rep($0, "/*URFD_VERSION*/", ver), "/*SAIRA_WOFF2*/", b64) }
' > "$TMP.html" "$INPUT"
echo -n 'extern const char monitor_html[] = R"RAWHTML(' >> "$TMP"
cat "$TMP.html" >> "$TMP"
echo ')RAWHTML";' >> "$TMP"
echo "" >> "$TMP"
echo "extern const unsigned int monitor_html_len = sizeof(monitor_html) - 1;" >> "$TMP"
mv -f "$TMP" "$OUTPUT"
echo "Generated $OUTPUT from $INPUT"
