#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Puts the eShop's 1024-pixel icons of the games in the console's Library into icons/.

The PC downloads them: the console contacts nobody. A game is found by its name in the
launcher's covers folder, or by a title ID given here.

  fetch-icons.py 192.168.1.20 [--data /data/eglantinenx2] [TITLE_ID ...]
"""
import argparse, ftplib, io, json, re, sys, time, unicodedata, urllib.request
from pathlib import Path

DATABASE = "https://raw.githubusercontent.com/blawar/titledb/master/{}.json"
PICTURES = "https://img-eshop.cdn.nintendo.net/"

def plain(name):
    name = unicodedata.normalize("NFKD", name.replace("\u2122", "").replace("\u00ae", ""))
    return re.sub(r"[^a-z0-9]", "", name.lower())

def database(region, cache):
    path = cache / f"{region}.json"
    if not path.is_file() or time.time() - path.stat().st_mtime > 7 * 86400:
        print(f"downloading the title list ({region})", flush=True)
        staged = path.with_suffix(".new")
        with urllib.request.urlopen(DATABASE.format(region), timeout=300) as reply:
            staged.write_bytes(reply.read())
        staged.replace(path)
    titles = {}
    for entry in json.loads(path.read_text(encoding="utf-8")).values():
        title, icon = str(entry.get("id") or "").upper(), entry.get("iconUrl") or ""
        if re.fullmatch(r"[0-9A-F]{13}000", title) and icon.startswith(PICTURES):
            titles[title] = (entry.get("name") or "", icon)
    return titles

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("host")
    parser.add_argument("titles", nargs="*", help="title IDs, beside the games the launcher knows")
    parser.add_argument("--port", type=int, default=2121)
    parser.add_argument("--data", default="/data/eglantinenx2")
    parser.add_argument("--region", default="US.en")
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/eglantine-icons")
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)
    titles = database(args.region, args.cache)
    by_name = {}
    for title, (name, _) in titles.items():
        # A Switch 2 title (04...) before a Switch one of the same name.
        if plain(name) and (plain(name) not in by_name or title.startswith("04")):
            by_name[plain(name)] = title

    ftp = ftplib.FTP()
    ftp.connect(args.host, args.port, timeout=20)
    ftp.login()
    def listing(folder):
        # The console's server has no NLST: names are the last column of its LIST.
        lines = []
        try:
            ftp.retrlines(f"LIST {folder}", lines.append)
        except ftplib.all_errors:
            return set()
        return {fields[8] for fields in (line.split(None, 8) for line in lines) if len(fields) == 9}
    wanted = {title.upper() for title in args.titles}
    for file in sorted(name for name in listing(f"{args.data}/covers") if name.endswith(".name")):
        text = io.BytesIO()
        ftp.retrbinary(f"RETR {args.data}/covers/{file}", text.write)
        name = text.getvalue().decode("utf-8", "replace").strip()
        key = plain(name)
        found = by_name.get(key) or by_name.get(re.sub(r"(digital)?(deluxe|standard|ultimate)edition$", "", key))
        print(f"{name}: {found or 'not in the title list'}")
        if found:
            wanted.add(found)
    if not wanted:
        sys.exit("no games: open the launcher's Library once, or give title IDs")
    try:
        ftp.mkd(f"{args.data}/icons")
    except ftplib.all_errors:
        pass
    present = listing(f"{args.data}/icons")
    failed = 0
    for title in sorted(wanted):
        if {f"{title}.jpg", f"{title}.png"} & present:
            print(f"{title}: already there")
            continue
        if title not in titles:
            print(f"{title}: not in the title list")
            failed += 1
            continue
        with urllib.request.urlopen(titles[title][1], timeout=60) as reply:
            picture = reply.read()
        if not picture.startswith(b"\xff\xd8\xff"):
            print(f"{title}: not a JPEG")
            failed += 1
            continue
        ftp.storbinary(f"STOR {args.data}/icons/{title}.jpg", io.BytesIO(picture))
        print(f"{title}: {titles[title][0]}, {len(picture) >> 10} KiB")
    ftp.quit()
    return 1 if failed else 0

if __name__ == "__main__":
    sys.exit(main())
