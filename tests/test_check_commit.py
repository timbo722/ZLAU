#!/usr/bin/env python3
"""Plants made-up forbidden files in a throwaway repo and checks that real "git commit" calls are refused.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import getpass
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEX = "0123456789abcdef" * 2                    # (not a real key)
GENERATED = "".join(f"void f_{0x8004000 + i * 16:08x}(Cpu *c) {{ (void)c; }}\n" for i in range(4))
FONT = open(os.path.join(ROOT, "res", "fonts", "NotoSansKR-Regular.ttf"), "rb").read()

REFUSED = {
    "exefs/main": b"anything", "sub dir/subsdk0": b"anything", "prod.keys": b"x", "a.bfres": b"x", "game.rpx": b"x",
    "renamed_program.txt": b"NSO0" + bytes(64), "renamed_model.dat": b"FRES" + bytes(64),
    "renamed_build.txt": b"\x7fELF" + bytes(64), "notes.txt": f"master_key_00 = {HEX}\n".encode(),
    "titles.txt": f"{HEX} = {HEX}\n".encode(), "chunk_000.c": GENERATED.encode(), "blob.dat": b"abc\0def",
    "big.txt": b"a" * ((1 << 20) + 1), "path.txt": f"C:/Users/{getpass.getuser()}/x\n".encode(), "\u00e9t\u00e9.txt": b"NSO0" + bytes(64),
    "mail.md": b"write to someone" + b"@" + b"example.com\n", "net.sh": b"ftp 192." + b"168.1.20\n", "net2.sh": b"ftp 10." + b"1.2.3:21\n",
    "res/fonts/NotoSansJP-Regular.ttf": b"\0\1\0\0" + bytes(64), "res/fonts/Other-Regular.ttf": FONT,
}
ACCEPTED = {
    "src/main.c": b"int main(void) { return 0; }\n", "README.md": b"# text\n",
    "ids.md": b"build id AE16F71E002AF8CB\n", "one.c": b"void f_08004000(Cpu *c);\n",
    "mail_ok.md": b"1+someone@users.noreply.github.com\n", "version.md": b"version 10.0.26300, 1.10.0.1.2\n",
    "res/fonts/NotoSansKR-Regular.ttf": FONT,
}


def main():
    failed = 0
    env = dict(os.environ, ZLAU_PYTHON=sys.executable.replace("\\", "/"))
    with tempfile.TemporaryDirectory() as d:
        def git(*a):
            return subprocess.run(["git", *a], cwd=d, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
        git("init", "-q")
        os.makedirs(os.path.join(d, "tools"))
        shutil.copy(os.path.join(ROOT, "tools", "check_commit.py"), os.path.join(d, "tools"))
        shutil.copytree(os.path.join(ROOT, ".githooks"), os.path.join(d, ".githooks"))
        for k, v in (("core.hooksPath", ".githooks"), ("user.name", "test"), ("user.email", "test@example.invalid"),
                     ("commit.gpgsign", "false"), ("core.autocrlf", "false")):
            git("config", k, v)
        for want, files in ((False, REFUSED), (True, ACCEPTED)):
            for path, data in files.items():
                full = os.path.join(d, path)
                os.makedirs(os.path.dirname(full), exist_ok=True)
                with open(full, "wb") as f:
                    f.write(data)
                added = git("add", "-f", "--", path)
                r = git("commit", "-q", "-m", "test")
                text = r.stdout.decode("utf-8", "replace")
                ok = added.returncode == 0 and (r.returncode == 0) == want and (want or "Commit refused: these" in text)
                failed += not ok
                print("ok  " if ok else "FAIL", "accepted" if r.returncode == 0 else "refused ", ascii(path))
                if not ok:
                    print(text)
                git("rm", "-q", "--cached", "-f", "--", path)
    print("FAILED" if failed else "all passed")
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
