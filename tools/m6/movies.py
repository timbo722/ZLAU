"""The game's three movies (VP9, too heavy for the Wii U's processor) as H.264, which the Wii U has a decoder chip for. Only the picture: the sound
keeps coming from the game's own file, and so does the time of every frame. So picture n here has to be picture n there: that is checked.
    movies.py <romfs> <out>          makes <out>/opening.h264, title.h264, ending.h264 from the player's own copy
A file: "ZLAUMOV1", then big-endian u32: width, height, number of pictures, Adler-32 of the original's first packet (movie.c knows the movie by it); then per picture: offset, size, time in ms, 1 if decoding can
start there; then the pictures (Annex B). No picture waits for a later one (no B-frames), so one goes in and one comes out.
Level 3.2 is the lowest one for 1280x720 with 60 pictures a second. The Wii U's decoder wants memory by level: 33 MiB for 4.1, 20 for this one (movie_wiiu.c says the same).
Needs ffmpeg: the package imageio-ffmpeg brings one. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, struct, subprocess, sys, zlib
from pathlib import Path
import imageio_ffmpeg
W, H = 1280, 720
FF = imageio_ffmpeg.get_ffmpeg_exe()

def times(file, stream='v:0'):
    """the time of every picture in ms, as ffmpeg decodes them"""
    r = subprocess.run([FF, '-hide_banner', '-loglevel', 'error', '-i', str(file), '-map', '0:' + stream, '-fps_mode', 'passthrough', '-enc_time_base', '1:1000',
                        '-vf', 'scale=16:16', '-f', 'framecrc', '-'], capture_output=True, text=True, check=True)
    return [int(l.split(',')[2]) for l in r.stdout.splitlines() if l and l[0] != '#']

def fingerprint(file):
    r = subprocess.run([FF, '-hide_banner', '-loglevel', 'error', '-i', str(file), '-map', '0:v:0', '-c', 'copy', '-frames:v', '1', '-f', 'rawvideo', '-'], capture_output=True, check=True)
    return zlib.adler32(r.stdout), len(r.stdout)

def pictures(b):
    """cuts an Annex B stream at its access unit delimiters (type 9: x264 puts one before every picture)"""
    at = [m.start() for m in re.finditer(rb'\x00\x00\x00\x01\x09', b)]
    assert at and at[0] == 0, 'no delimiters'
    return [b[a:z] for a, z in zip(at, at[1:] + [len(b)])]

def convert(src, out):
    T = times(src); mark, first = fingerprint(src)
    raw = subprocess.run([FF, '-hide_banner', '-loglevel', 'error', '-i', str(src), '-map', '0:v:0', '-fps_mode', 'passthrough', '-vf', f'scale={W}:{H}:flags=lanczos', '-pix_fmt', 'yuv420p',
                          '-c:v', 'libx264', '-preset', 'slow', '-profile:v', 'high', '-level', '3.2', '-crf', '18', '-maxrate', '12M', '-bufsize', '12M', '-bf', '0', '-refs', '3', '-g', '60',
                          '-x264-params', 'aud=1:repeat-headers=1:scenecut=40:slices=1:open-gop=0', '-f', 'h264', '-'], capture_output=True, check=True).stdout
    P = pictures(raw)
    if len(P) != len(T): raise SystemExit(f'{src}: {len(T)} pictures, but {len(P)} after converting')
    if any(b <= a for a, b in zip(T, T[1:])): raise SystemExit(f'{src}: times that go backwards')
    key = [int(bool(re.search(rb'\x00\x00\x01[\x65\x45\x25]', p))) for p in P]
    assert key[0], 'does not start with a whole picture'
    at, table = 24 + 16 * len(P), b''
    for p, t, k in zip(P, T, key): table += struct.pack('>4I', at, len(p), t, k); at += len(p)
    out.write_bytes(b'ZLAUMOV1' + struct.pack('>4I', W, H, len(P), mark) + table + b''.join(P))
    print(f'{src.name}: {len(P)} pictures, {T[0]} to {T[-1]} ms, {sum(key)} starting points, largest {max(map(len, P)) / 1024:.0f} KiB; {src.stat().st_size / 2**20:.1f} -> {at / 2**20:.1f} MiB; first packet {first} bytes, {mark:08x}')

def main():
    src, out = Path(sys.argv[1]) / 'region_common/movie', Path(sys.argv[2]); out.mkdir(parents=True, exist_ok=True)
    for n in sys.argv[3:] or ('title', 'opening', 'ending'): convert(src / f'{n}.webm', out / f'{n}.h264')
if __name__ == '__main__': main()
