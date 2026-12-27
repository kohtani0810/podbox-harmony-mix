"""Run the Linux iPod Video simulator queue tests in isolated directories."""

import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import wave

TESTS = Path(__file__).resolve().parent
PLAYLIST = TESTS.parent / "playlist.c"
COMMIT = ("root_menu", "sim_open", "sim_close", "sim_write", "sim_fsync",
          "sim_rename", "sim_remove", "usb_host_wants_storage")
PLAYBACK = ("root_menu", "sim_write", "sim_rename", "sim_close", "audio_status")


def recipe(build, source, target):
    output = subprocess.check_output(
        ["make", "-n", "-W", source, target], cwd=build, text=True, timeout=60)
    for line in output.replace(chr(92) + "\n", " ").splitlines():
        if str(source) in line and str(target) in line:
            args = shlex.split(line)
            if "-o" in args and args[args.index("-o") + 1] == str(target):
                return args
    raise RuntimeError(f"Missing build recipe for {target} in {build}")


def compile_harness(build, root, name, wraps):
    obj = build / "apps-ipod/playlist/playlist.o"
    exe = root / name
    source = TESTS / f"instantmix_{name}_sim.c"
    test_obj = exe.with_suffix(".o")
    cc = recipe(build, PLAYLIST, obj)
    subprocess.run([*cc[:cc.index("-c")], "-UNDEBUG", "-Werror", "-c", source,
                    "-o", test_obj], cwd=build, check=True, timeout=60)
    link = recipe(build, obj, build / "rockboxui")
    link[link.index("-o") + 1] = str(exe)
    link = [a for a in link if not a.startswith("-Wl,-Map,")]
    subprocess.run([*link, *(f"-Wl,--wrap={item}" for item in wraps), test_obj],
                   cwd=build, check=True, timeout=60)
    return exe


def disk(root, name, *, playback=False):
    where = root / name
    (where / "simdisk/.rockbox").mkdir(parents=True)
    music = where / "simdisk/Music"
    music.mkdir()
    pair = ("Old.wav", "日本語.wav") if playback else ("旧曲.wav", "新曲.wav")
    for track in (*pair, "Second.wav"):
        with wave.open(str(music / track), "wb") as audio:
            audio.setparams((2, 2, 44100, 0, "NONE", "not compressed"))
            audio.writeframes(bytes(44100 * 4 * 5))
    return where


def run(exe, where, *, crash=False, phase=None, expected=None, no_old=False, recovery=False):
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    for key, value in {
        "IM317_PHASE": phase, "IM317_EXPECT": expected,
        "IM317_CRASH": "1" if crash else None, "IM317_NO_OLD": "1" if no_old else None,
        "IM317_RECOVERY_FAULT": "1" if recovery else None,
    }.items():
        if value is not None:
            env[key] = value
        else:
            env.pop(key, None)
    r = subprocess.run([exe], cwd=where, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=18)
    if r.returncode != (86 if crash else 0):
        text = r.stdout.decode(errors="replace").splitlines()
        raise RuntimeError(f"{where.name} {phase} {expected}: status {r.returncode}\n"
                           + "\n".join(text[-34:]))


FAILURES = ("write-candidate", "sync-candidate", "close-candidate", "sync-live",
            "write-resume1", "sync-resume1", "close-resume1", "rename-resume1",
            "write-undo", "sync-undo", "close-undo", "write-marker", "sync-marker", "close-marker",
            "rename-marker", "rename-live", "write-resume2", "sync-resume2",
            "close-resume2", "rename-resume2", "retire",
            "late-live", "late-resume", "late-marker")
INTERRUPTIONS = ("write-candidate", "sync-candidate", "sync-live", "write-resume1",
                 "sync-resume1", "rename-resume1", "write-undo", "sync-undo",
                 "write-marker", "sync-marker", "rename-marker", "rename-live",
                 "write-resume2", "sync-resume2", "rename-resume2", "before-retire",
                 "retire")


def test_commit(root, exe):
    for phase in FAILURES:
        where = disk(root, "fail-" + phase)
        run(exe, where, phase=phase)
        run(exe, where, expected="old")
        print("PASS handled", phase)
    for phase in INTERRUPTIONS:
        where = disk(root, "crash-" + phase)
        run(exe, where, crash=True, phase=phase)
        expected = "new" if phase == "retire" else "old"
        run(exe, where, expected=expected)
        run(exe, where, expected=expected)
        print("PASS process exit at", phase, "->", expected)
    for phase in ("rollback-fails", "usb-after-live"):
        where = disk(root, phase)
        run(exe, where, phase=phase)
        run(exe, where, expected="old")
        run(exe, where, expected="old")
        print("PASS persistent rollback failure or USB and restart:", phase)
    where = disk(root, "repeated-recovery")
    run(exe, where, crash=True, phase="rename-live")
    for phase in ("write-restore", "rename-restore", "rename-resume1"):
        run(exe, where, crash=True, phase=phase, expected="old", recovery=True)
    run(exe, where, expected="old")
    run(exe, where, expected="old")
    print("PASS interrupted and repeated recovery")
    where = disk(root, "no-old-rollback")
    run(exe, where, crash=True, phase="rename-live", no_old=True)
    run(exe, where, expected="absent")
    run(exe, where, expected="absent")
    where = disk(root, "no-old-commit")
    run(exe, where, no_old=True)
    run(exe, where, expected="new")
    print("PASS prior absence, rollback and first commit")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="configured Linux simulator build")
    parser.add_argument("codec", type=Path, help="matching SIM wav.codec")
    args = parser.parse_args()
    build = args.build.resolve()
    if not args.codec.is_file():
        parser.error(f"missing WAV codec: {args.codec}")
    subprocess.run(["make", "-j2", build / "rockboxui"], cwd=build, check=True,
                   timeout=300)
    with tempfile.TemporaryDirectory(prefix="instantmix-sim-") as temp:
        root = Path(temp)
        test_commit(root, compile_harness(build, root, "commit", COMMIT))
        exe = compile_harness(build, root, "playback", PLAYBACK)
        where = disk(root, "normal", playback=True)
        codecs = where / "simdisk/.rockbox/codecs"
        codecs.mkdir()
        shutil.copyfile(args.codec, codecs / "wav.codec")
        run(exe, where)
        if not (where / "simdisk/im309-restart").exists():
            raise RuntimeError("playback did not reach the restart checkpoint")
        run(exe, where)
        print("PASS WAV playback and resume in a new process")


if __name__ == "__main__":
    main()
