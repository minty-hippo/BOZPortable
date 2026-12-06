#!/usr/bin/env python3
"""Package a lightweight, Zombies-only portable install from a retail BO1 directory."""

import argparse
import json
import os
import shutil
import sys
from pathlib import Path


def format_bytes(num_bytes: int) -> str:
    for unit in ("B", "KB", "MB", "GB"):
        if num_bytes < 1024:
            return f"{num_bytes:.1f} {unit}"
        num_bytes /= 1024
    return f"{num_bytes:.2f} TB"


def detect_language(game_dir: Path, manifest: dict) -> tuple[str, str]:
    loc_file = next(
        (p for p in game_dir.iterdir() if p.is_file() and p.name.lower() == "localization.txt"),
        None,
    )
    lang = "english"
    if loc_file:
        first_line = loc_file.read_text(encoding="utf-8", errors="ignore").splitlines()
        if first_line and first_line[0].strip():
            lang = first_line[0].strip().lower()
    prefix = manifest["language_prefixes"].get(lang, "en")
    return lang, prefix


def build_allowed_ff_stems(manifest: dict, selected_maps: list[str], lang_prefix: str) -> set[str]:
    base_stems = set(manifest["core_fastfiles"])
    for m in selected_maps:
        base_stems.add(m)
        base_stems.add(f"{m}_patch")

    allowed = set()
    for stem in base_stems:
        allowed.add(stem.lower())
        allowed.add(f"{lang_prefix}_{stem}".lower())
        allowed.add(f"localized_{stem}".lower())
    return allowed


def collect_files(
    game_dir: Path,
    manifest: dict,
    selected_maps: list[str],
    lang: str,
    lang_prefix: str,
    include_videos: bool,
) -> list[tuple[Path, Path]]:
    planned: list[tuple[Path, Path]] = []
    allowed_ff = build_allowed_ff_stems(manifest, selected_maps, lang_prefix)

    for item in game_dir.iterdir():
        if item.is_file() and item.name.lower() == "localization.txt":
            planned.append((item, Path("localization.txt")))

    zone_dir = next((p for p in game_dir.iterdir() if p.is_dir() and p.name.lower() == "zone"), None)
    if not zone_dir:
        raise FileNotFoundError(f"No 'zone' directory found in {game_dir}")

    allowed_zone_dirs = {"common", lang.lower()}
    for sub in zone_dir.iterdir():
        if not sub.is_dir() or sub.name.lower() not in allowed_zone_dirs:
            continue
        for ff in sub.iterdir():
            if not ff.is_file():
                continue
            if ff.suffix.lower() == ".ff" and ff.stem.lower() in allowed_ff:
                planned.append((ff, Path("zone") / sub.name / ff.name))

    main_dir = next((p for p in game_dir.iterdir() if p.is_dir() and p.name.lower() == "main"), None)
    if not main_dir:
        raise FileNotFoundError(f"No 'main' directory found in {game_dir}")

    for item in main_dir.iterdir():
        if item.is_file() and item.suffix.lower() == ".iwd":
            name_l = item.name.lower()
            if name_l.startswith("localized_") and not name_l.startswith(f"localized_{lang}_"):
                continue
            planned.append((item, Path("main") / item.name))

    if include_videos:
        vid_dir = next((p for p in main_dir.iterdir() if p.is_dir() and p.name.lower() == "video"), None)
        if vid_dir:
            core_vids = {v.lower() for v in manifest["core_videos"]}
            map_prefixes = tuple(m.lower() for m in selected_maps)
            for bik in vid_dir.iterdir():
                if not bik.is_file() or bik.suffix.lower() != ".bik":
                    continue
                name_l = bik.name.lower()
                if name_l in core_vids or name_l.startswith(map_prefixes):
                    planned.append((bik, Path("main") / "video" / bik.name))

    return planned


def transfer_file(src: Path, dst: Path, mode: str) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() or dst.is_symlink():
        dst.unlink()
    if mode == "symlink":
        dst.symlink_to(src.resolve())
    elif mode == "hardlink":
        os.link(src, dst)
    else:
        shutil.copy2(src, dst)


def main() -> int:
    parser = argparse.ArgumentParser(description="Create a lightweight BO1 Zombies portable folder.")
    parser.add_argument("game_dir", type=Path, help="Path to retail Call of Duty: Black Ops folder")
    parser.add_argument("out_dir", type=Path, help="Destination portable folder")
    parser.add_argument(
        "--manifest",
        type=Path,
        default=Path(__file__).with_name("zombies_manifest.json"),
        help="Path to zombies_manifest.json",
    )
    parser.add_argument(
        "--maps",
        nargs="+",
        default=["all"],
        help="Map aliases or raw names (e.g., kino five derriese) or 'all' (default: all)",
    )
    parser.add_argument(
        "--repo-dir",
        type=Path,
        default=None,
        help="Optional MisaDev4/bo1-zombies-decompiled root to also copy data/main/ and mods/",
    )
    parser.add_argument("--no-videos", action="store_true", help="Omit all .bik videos to save space")
    parser.add_argument(
        "--mode",
        choices=("copy", "hardlink", "symlink"),
        default="copy",
        help="Transfer mode (default: copy; use hardlink/symlink for zero-copy local builds)",
    )
    parser.add_argument("--dry-run", action="store_true", help="List files and size without writing")
    args = parser.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    all_map_lookup = {**manifest["base_maps"], **manifest["dlc_maps"]}

    if "all" in [m.lower() for m in args.maps]:
        selected_maps = list(all_map_lookup.values())
    else:
        selected_maps = [all_map_lookup.get(m.lower(), m.lower()) for m in args.maps]
        # Zombies-only port: never import multiplayer (mp_*) or campaign levels.
        known = set(all_map_lookup.values())
        rejected = [m for m in selected_maps if m not in known]
        if rejected:
            print(f"Refusing non-Zombies maps: {', '.join(rejected)}", file=sys.stderr)
            print(f"Valid: {', '.join(sorted(all_map_lookup))} or {', '.join(sorted(known))}", file=sys.stderr)
            return 2

    lang, lang_prefix = detect_language(args.game_dir, manifest)
    files = collect_files(
        args.game_dir,
        manifest,
        selected_maps,
        lang,
        lang_prefix,
        include_videos=not args.no_videos,
    )

    total_bytes = sum(src.stat().st_size for src, _ in files)
    print(f"Detected language : {lang} (prefix: {lang_prefix}_)")
    print(f"Selected maps     : {', '.join(selected_maps)}")
    print(f"Matched files     : {len(files)} ({format_bytes(total_bytes)})")

    if args.dry_run:
        for _, rel in files:
            print(f"  + {rel}")
        return 0

    for src, rel in files:
        transfer_file(src, args.out_dir / rel, args.mode)

    if args.repo_dir:
        for sub_src, sub_dst in ((args.repo_dir / "data" / "main", args.out_dir / "main"),
                                 (args.repo_dir / "mods", args.out_dir / "mods")):
            if sub_src.is_dir():
                shutil.copytree(sub_src, sub_dst, dirs_exist_ok=True)

    print(f"Portable Zombies folder ready at: {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())