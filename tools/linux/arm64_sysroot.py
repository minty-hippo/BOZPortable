#!/usr/bin/env python3
"""A Linux arm64 sysroot from Ubuntu's arm64 packages (ports.ubuntu.com), for cross-compiling BOZportable on an x86_64
Linux (tools/linux/build_arm64.sh). No root, no apt: the package index is read, the wanted packages and the libraries
and headers they depend on are downloaded and unpacked with dpkg-deb, and absolute symlinks are made relative so they
stay inside the sysroot.

    arm64_sysroot.py <sysroot folder>
"""
import lzma
import os
import subprocess
import sys
import urllib.request

MIRROR = "http://ports.ubuntu.com/ubuntu-ports"
SUITES = ["noble", "noble-updates"]
COMPONENTS = ["main", "universe"]

WANTED = [
    # the C / C++ runtime and the kernel headers
    "libc6-dev", "linux-libc-dev", "libgcc-13-dev", "libstdc++-13-dev",
    # the game's own Vulkan renderer: the loader's headers and library (the device's own loader runs it), shaderc
    "libvulkan-dev", "libshaderc-dev",
    # libvpx (the game links it: WebM)
    "libvpx-dev",
    # SDL3's video, audio and input backends (headers; SDL loads the libraries at run time)
    "libx11-dev", "libxext-dev", "libxrandr-dev", "libxcursor-dev", "libxi-dev", "libxss-dev", "libxfixes-dev",
    "libxtst-dev", "libxkbcommon-dev", "libwayland-dev", "wayland-protocols", "libdecor-0-dev", "libegl-dev",
    "libgl-dev", "libgles-dev", "libdrm-dev", "libgbm-dev", "libasound2-dev", "libpulse-dev", "libpipewire-0.3-dev",
    "libudev-dev", "libdbus-1-dev",
]

# dependencies not followed: programs and tools a sysroot doesn't need
SKIP = {"libc-dev-bin", "libc-bin", "dpkg", "debconf", "perl", "perl-base", "python3", "coreutils", "base-files",
        "tar", "install-info", "gcc-13", "g++-13", "cpp-13", "binutils", "pkgconf", "pkg-config", "libpkgconf3",
        "libpipewire-0.3-common", "pipewire-bin", "adduser", "sensible-utils", "init-system-helpers"}


def fetch(url):
    with urllib.request.urlopen(url, timeout=120) as r:
        return r.read()


def load_index():
    pkgs, provides = {}, {}
    for suite in SUITES:
        for comp in COMPONENTS:
            url = f"{MIRROR}/dists/{suite}/{comp}/binary-arm64/Packages.xz"
            print("index:", url, flush=True)
            text = lzma.decompress(fetch(url)).decode("utf-8", "replace")
            for block in text.split("\n\n"):
                fields, last = {}, None
                for line in block.split("\n"):
                    if line.startswith(" ") and last:
                        fields[last] += "\n" + line
                    elif ":" in line:
                        k, v = line.split(":", 1)
                        fields[k] = v.strip()
                        last = k
                name = fields.get("Package")
                if not name:
                    continue
                pkgs[name] = fields  # noble-updates comes later: its version wins
                for p in fields.get("Provides", "").split(","):
                    p = p.strip().split(" ")[0]
                    if p:
                        provides.setdefault(p, name)
    return pkgs, provides


def dep_names(field):
    out = []
    for alt in field.split(","):
        alt = alt.strip()
        if not alt:
            continue
        first = alt.split("|")[0].strip().split(" ")[0].split(":")[0]
        out.append(first)
    return out


def follow(name):
    if name in SKIP:
        return False
    return (name.startswith("lib") or name.endswith("-dev") or name.endswith("-base") or name.startswith("x11proto")
            or name in ("linux-libc-dev", "wayland-protocols", "mesa-common-dev", "xtrans-dev"))


def resolve(pkgs, provides):
    todo, seen = list(WANTED), set()
    while todo:
        n = todo.pop()
        if n in seen:
            continue
        real = n if n in pkgs else provides.get(n)
        if not real:
            print("  (no package for", n, ")", flush=True)
            seen.add(n)
            continue
        seen.add(n)
        seen.add(real)
        f = pkgs[real]
        for field in ("Pre-Depends", "Depends"):
            for d in dep_names(f.get(field, "")):
                if d not in seen and follow(d):
                    todo.append(d)
    return sorted({n if n in pkgs else provides[n] for n in seen if n in pkgs or n in provides})


def relink(root):
    for dirpath, dirnames, filenames in os.walk(root):
        for name in dirnames + filenames:
            p = os.path.join(dirpath, name)
            if os.path.islink(p):
                t = os.readlink(p)
                if t.startswith("/"):
                    target = os.path.join(root, t.lstrip("/"))
                    os.remove(p)
                    os.symlink(os.path.relpath(target, os.path.dirname(p)), p)


def main():
    root = os.path.abspath(sys.argv[1])
    debs = os.path.join(root + ".debs")
    os.makedirs(root, exist_ok=True)
    os.makedirs(debs, exist_ok=True)
    pkgs, provides = load_index()
    names = resolve(pkgs, provides)
    print(len(names), "packages", flush=True)
    for n in names:
        fn = pkgs[n]["Filename"]
        local = os.path.join(debs, os.path.basename(fn))
        if not os.path.exists(local):
            print("get", n, flush=True)
            data = fetch(f"{MIRROR}/{fn}")
            with open(local + ".part", "wb") as f:
                f.write(data)
            os.replace(local + ".part", local)
        subprocess.run(["dpkg-deb", "-x", local, root], check=True)
    # Ubuntu's merged /usr: /lib and /lib64 are /usr/lib
    for d in ("lib", "lib64", "bin", "sbin"):
        p = os.path.join(root, d)
        if not os.path.exists(p) and not os.path.islink(p):
            os.symlink(os.path.join("usr", d), p)
    relink(root)
    with open(os.path.join(root, ".bo1z-sysroot"), "w") as f:
        f.write("\n".join(names) + "\n")
    print("sysroot ready:", root, flush=True)


if __name__ == "__main__":
    main()
