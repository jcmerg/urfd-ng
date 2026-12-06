"""Patches an ini file of a stack's config with a fragment.

Fragment syntax (one line each, "#" starts a comment line):
  Key = value     replaces all lines of Key (several lines of one key replace
                  them together); inside a [Section] scope only that section's
                  lines, without a section line anywhere in the file
  Key = -         removes the key
  +Key = value    appends a line after the last line of Key in scope, or at the
                  end of the section / file when the key is missing
  [Section]       scopes the following keys; the section is added at the end of
                  the file when missing

  python3 tools/ini_patch.py <ini> <patch>"""
import re
import sys


def _section_range(lines, section):
    """Return (start, end) of the lines in scope: the body of [section], or the whole file."""
    if section is None:
        return 0, len(lines)
    head = re.compile(rf"\s*\[{re.escape(section)}\]\s*$")
    for i, line in enumerate(lines):
        if head.match(line):
            end = len(lines)
            for j in range(i + 1, len(lines)):
                if re.match(r"\s*\[", lines[j]):
                    end = j
                    break
            return i + 1, end
    # Missing: add the section at the end of the file.
    if lines and lines[-1].strip():
        lines.append("")
    lines.append(f"[{section}]")
    return len(lines), len(lines)


def _end_of_body(lines, start, end):
    """End of a section body without its trailing blank lines."""
    while end > start and not lines[end - 1].strip():
        end -= 1
    return end


def apply(ini_text, patch_text):
    lines = ini_text.splitlines()
    section = None
    replaced = set()  # (section, key) already replaced by this fragment
    for p in patch_text.splitlines():
        s = p.strip()
        if not s or s.startswith("#"):
            continue
        m = re.fullmatch(r"\[([^\]]+)\]", s)
        if m:
            section = m.group(1).strip()
            _section_range(lines, section)  # adds the section when missing
            continue
        key, value = (x.strip() for x in s.split("=", 1))
        append = key.startswith("+")
        key = key.lstrip("+").strip()
        start, end = _section_range(lines, section)
        pat = re.compile(rf"\s*{re.escape(key)}\s*=")
        hit = [i for i in range(start, end) if pat.match(lines[i])]
        new = [] if value == "-" else [f"{key} = {value}"]
        if append:
            at = hit[-1] + 1 if hit else _end_of_body(lines, start, end)
        elif (section, key) in replaced:
            at = hit[-1] + 1 if hit else _end_of_body(lines, start, end)
        else:
            replaced.add((section, key))
            at = hit[0] if hit else _end_of_body(lines, start, end)
            for i in reversed(hit):
                del lines[i]
        lines[at:at] = new
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    ini, patch = sys.argv[1], sys.argv[2]
    with open(ini) as f:
        text = f.read()
    with open(patch) as f:
        ptext = f.read()
    with open(ini, "w") as f:
        f.write(apply(text, ptext))
