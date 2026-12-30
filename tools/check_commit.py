#!/usr/bin/env python3
"""
check_commit.py - refuses a commit that contains game files, keys, generated game code, builds, the name of your user folder,
email addresses or addresses in a home network.

Run by .githooks/pre-commit. Turn it on once per clone with:  git config core.hooksPath .githooks
It looks at what is staged, not at .gitignore, so it also catches files added with "git add -f".
Only a safety net: a file it accepts can still be something that must not be shared.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
"""
import getpass
import re
import subprocess
import sys

MAX_SIZE = 1 << 20

BLOCKED_NAMES = {"main", "rtld", "sdk", "prod.keys", "title.keys", "dev.keys", "otp.bin", "seeprom.bin"}
BLOCKED_EXT = {
    # dumps and keys
    "keys", "nso", "nro", "nca", "nsp", "nsz", "xci", "xcz", "npdm", "tik", "cert",
    # original and converted assets
    "arc", "bfres", "bntx", "bfsha", "bnsh", "sharcb", "bfstm", "bfstp", "bfwav", "bfwar", "bfsar", "bars", "msbt",
    "msbp", "bffnt", "bfttf", "bfotf", "bfevfl", "ptcl", "leb", "lvb", "ldb", "gsheet", "drsb", "kar", "vibs", "evhb",
    "gfd", "gsh", "gtx", "dds", "astc", "webm", "mp4", "h264", "zs", "szs", "sarc", "pak",
    # builds
    "o", "obj", "a", "so", "dll", "exe", "elf", "rpx", "rpl", "wuhb", "wua", "wud", "wux", "apk", "zip", "7z", "rar",
    "tgz", "gz", "bc", "sav",
}
# File starts, for renamed files
MAGIC = {
    b"NSO0": "Switch program", b"PFS0": "Switch package", b"FRES": "game model", b"BNTX": "game texture",
    b"FSHA": "game shader", b"BNSH": "game shader", b"FSTM": "game audio", b"FSAR": "game audio",
    b"FWAV": "game audio", b"BARS": "game audio", b"MsgStdBn": "game text", b"MsgPrjBn": "game text",
    b"SARC": "game archive", b"VFXB": "game effect", b"FFNT": "game font", b"Yaz0": "compressed game file",
    b"BFEVFL": "game event", b"META": "Switch program info", b"Gfx2": "Wii U shader or texture", b"TXBC": "packed game code",
    b"\x7fELF": "compiled program", b"WUHB": "Wii U build", b"PK\x03\x04": "archive", b"7z\xbc\xaf": "archive",
    b"\x28\xb5\x2f\xfd": "compressed file", b"\x1f\x8b": "compressed file", b"\x1aE\xdf\xa3": "movie",
}
# "name = 32 or more hex digits" (as in prod.keys), and "32 hex digits = 32 hex digits" (title.keys)
KEY_LINE = re.compile(rb"^\s*[0-9A-Za-z_]+\s*=\s*[0-9A-Fa-f]{32,}\s*$", re.M)
# Functions as the recompilers write them: one per game function, named by its address
GENERATED_FN = re.compile(rb"^\s*(?:static\s+)?void\s+(?:f|fn|sub|func)_[0-9A-Fa-f]{6,}\s*\(\s*(?:Cpu|CPU)\s*\*", re.M)

# Free fonts that come with ZLAU (licence: res/fonts/OFL-NotoSansCJK.txt): the only binary files, and the only ones over the limit
FONT = re.compile(r"res/fonts/NotoSans(JP|KR|SC|TC)-Regular\.ttf")
EMAIL = re.compile(rb"(?<![A-Za-z0-9._%+-])[A-Za-z0-9._%+-]+@(?:[A-Za-z0-9-]+\.)+[A-Za-z]{2,}")
EMAIL_OK = (b"@users.noreply.github.com", b".invalid")
HOME_NET = re.compile(rb"(?<![0-9.])(?:10\.\d{1,3}|192\.168|172\.(?:1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}(?![0-9.])")

USER = getpass.getuser().lower().encode()            # (so that no path with it gets out)


def git(*args):
    return subprocess.run(["git", *args], stdout=subprocess.PIPE, check=True).stdout


def problem(path, data):
    """Why this file can't be committed, or None"""
    name = path.rsplit("/", 1)[-1].lower()
    if name in BLOCKED_NAMES or re.fullmatch(r"subsdk\d", name):
        return "has the name of a game program or key file"
    if "." in name and name.rsplit(".", 1)[-1] in BLOCKED_EXT:
        return "is a game file, key file or build (by its extension)"
    for magic, what in MAGIC.items():
        if data.startswith(magic):
            return f"starts like a {what}"
    if data[0x100:0x104] == b"HEAD" or data[0x10:0x14] == b"NRO0":
        return "starts like a Switch program or cartridge"
    if FONT.fullmatch(path) and data[:4] == b"\0\1\0\0" and "SIL Open Font License".encode("utf-16-be") in data and len(data) < 6 << 20:
        return None
    if KEY_LINE.search(data):
        return "contains what looks like an encryption key"
    if len(GENERATED_FN.findall(data)) >= 3:
        return "looks like code generated from the game"
    if len(USER) > 3 and re.search(rb"(?<![0-9a-z])" + re.escape(USER) + rb"(?![0-9a-z])", (path + "\n").encode("utf-8", "replace").lower() + data.lower()):
        return "contains the name of your user folder on this computer"
    if any(not m.lower().endswith(EMAIL_OK) for m in EMAIL.findall(data)):
        return "contains an email address"
    if HOME_NET.search(data):
        return "contains an address in a home network"
    if b"\0" in data[:8192]:
        return "is a binary file (none are expected in this repo)"
    if len(data) > MAX_SIZE:
        return f"is larger than {MAX_SIZE >> 20} MiB"
    return None


def main():
    staged = git("diff", "--cached", "--name-only", "--no-renames", "--diff-filter=d", "-z").split(b"\0")
    bad = []
    for raw in filter(None, staged):
        path = raw.decode("utf-8", "surrogateescape")
        entry = git("ls-files", "-s", "-z", "--", f":(top,literal){path}")
        if entry.startswith(b"160000"):
            bad.append((path, "is a nested git repository"))
            continue
        why = problem(path, git("cat-file", "blob", entry.split()[1].decode()))
        if why:
            bad.append((path, why))
    if bad:
        print("Commit refused: these files must not be in the repo.", file=sys.stderr)
        for path, why in bad:
            print(f"  {ascii(path)[1:-1]}: {why}", file=sys.stderr)
        print('Take a file out with:  git restore --staged <file>  (or: git rm --cached <file>)', file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
