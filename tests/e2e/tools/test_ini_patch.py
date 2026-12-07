import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from ini_patch import apply  # noqa: E402


def lines(text):
    return text.splitlines()


def test_replace_as_before():
    ini = "A = 1\nCodecPlugin = old1\nCodecPlugin = old2\nB = 2\n"
    out = apply(ini, "CodecPlugin = n1\nCodecPlugin = n2\n")
    assert lines(out) == ["A = 1", "CodecPlugin = n1", "CodecPlugin = n2", "B = 2"]


def test_replace_missing_key_added_at_end():
    assert lines(apply("A = 1\n", "B = 2\n")) == ["A = 1", "B = 2"]


def test_remove_dash():
    assert lines(apply("A = 1\nB = 2\n", "A = -\n")) == ["B = 2"]


def test_append_keeps_existing():
    out = apply("CodecPlugin = a\nX = 1\n", "+CodecPlugin = b\n")
    assert lines(out) == ["CodecPlugin = a", "CodecPlugin = b", "X = 1"]


def test_append_missing_key_goes_to_end():
    assert lines(apply("A = 1\n", "+Load = x.so\n")) == ["A = 1", "Load = x.so"]


def test_section_scoped_key():
    ini = "[Other]\nLoad = keep.so\n\n[Plugins]\nLoad = a.so\n\n[Tail]\nZ = 1\n"
    out = apply(ini, "[Plugins]\n+Load = x.so\n")
    assert lines(out) == ["[Other]", "Load = keep.so", "", "[Plugins]",
                          "Load = a.so", "Load = x.so", "", "[Tail]", "Z = 1"]


def test_section_append_new_key_at_section_end():
    ini = "[Plugins]\nA = 1\n\n[Tail]\nZ = 1\n"
    out = apply(ini, "[Plugins]\n+Load = x.so\n")
    assert lines(out) == ["[Plugins]", "A = 1", "Load = x.so", "", "[Tail]", "Z = 1"]


def test_section_replace_scoped():
    ini = "[A]\nK = 1\n[B]\nK = 2\n"
    assert lines(apply(ini, "[B]\nK = 9\n")) == ["[A]", "K = 1", "[B]", "K = 9"]


def test_section_added_once():
    ini = "A = 1\n"
    patch = "[Foo]\nBar = 1\nBaz = 2\n"
    once = apply(ini, patch)
    twice = apply(once, patch)
    assert lines(twice) == ["A = 1", "", "[Foo]", "Bar = 1", "Baz = 2"]
    assert twice == once
