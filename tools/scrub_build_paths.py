#!/usr/bin/env python3
"""Scrub the build machine's home folder from the files of a package before it is published.

Compilers and linkers write build paths into binaries (debug-file paths, __FILE__ in asserts, library search paths,
install prefixes of bundled libraries). This replaces the account name in those paths with a filler of the same
length, so every offset in the files stays as it was, then checks that nothing is left:

    <drive>:\\Users\\<name>\\   <drive>:/Users/<name>/   /mnt/<drive>/Users/<name>/   /home/<name>/   /Users/<name>/

as plain bytes and as UTF-16 (Windows strings), in any letter case. The names default to the account running this
(USER, USERNAME, the home folder's name); --name adds more.

    scrub_build_paths.py <folder or file>... [--name NAME]... [--check]

--check only reports. The exit code is 1 when anything is left.
"""
import argparse
import getpass
import os
import re
import sys


def account_names(extra):
    names = set(n for n in extra if n)
    for v in (os.environ.get("USER"), os.environ.get("USERNAME"), os.path.basename(os.path.expanduser("~"))):
        if v and v not in ("root", "~"):
            names.add(v)
    try:
        names.add(getpass.getuser())
    except Exception:
        pass
    return sorted(n for n in names if len(n) >= 2)


def filler(n):
    return ("user" * (n // 4 + 1))[:n]


def patterns(name):
    """(regex, replacement-maker) for ASCII and UTF-16LE text."""
    out = []
    esc = re.escape(name.encode("ascii", "ignore"))
    if not esc:
        return out
    # the name between a "Users" or "home" folder and a separator
    ascii_re = re.compile(rb"(?i)((?:users|home)[\\/]+)(" + esc + rb")(?=[\\/\"'\x00:;]|$)")
    out.append((ascii_re, lambda m: m.group(1) + filler(len(m.group(2))).encode("ascii")))
    w = lambda s: b"".join(re.escape(bytes([c])) + b"\x00" for c in s)
    sep = rb"(?:\\\x00|/\x00)+"
    utf16_re = re.compile(rb"(?i)((?:" + w(b"users") + rb"|" + w(b"home") + rb")" + sep + rb")(" + w(name.encode("ascii", "ignore")) + rb")")
    out.append((utf16_re, lambda m: m.group(1) + filler(len(name)).encode("utf-16-le")))
    return out


def scrub_file(path, pats, check):
    with open(path, "rb") as f:
        data = f.read()
    total = 0
    for rx, rep in pats:
        data, n = rx.subn(rep, data)
        total += n
    if total and not check:
        with open(path, "r+b") as f:
            f.write(data)
    return total


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--name", action="append", default=[])
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    names = account_names(a.name)
    pats = [p for n in names for p in patterns(n)]
    files = []
    for p in a.paths:
        if os.path.isdir(p):
            for root, _, fs in os.walk(p):
                files += [os.path.join(root, f) for f in fs if not os.path.islink(os.path.join(root, f))]
        elif os.path.isfile(p):
            files.append(p)
    changed = 0
    for f in files:
        n = scrub_file(f, pats, a.check)
        if n:
            changed += 1
            print(("found" if a.check else "scrubbed") + " %d in %s" % (n, f))
    left = 0 if not a.check else changed
    if not a.check:
        # what is left (nothing, or a form this doesn't know)
        for f in files:
            left += 1 if scrub_file(f, pats, True) else 0
    print("%d of %d files %s; %d with build paths left" % (changed, len(files), "to scrub" if a.check else "scrubbed", left))
    return 1 if left else 0


if __name__ == "__main__":
    sys.exit(main())
