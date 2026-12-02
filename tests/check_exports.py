#!/usr/bin/env python3
"""Independently parse the .json and .gdr files written by test_export and
check every field and input against what was exported."""
import json, sys, msgpack

d = sys.argv[1] if len(sys.argv) > 1 else "."
name = 'Test "Level" \\ with ünicode\nand newline'
fails = 0

def check(cond, msg):
    global fails
    print(f"[{'PASS' if cond else 'FAIL'}] {msg}")
    if not cond:
        fails += 1

for suffix, n in (("", 37), ("_big", 70000)):
    expected = [(i * 7 + 3, i % 2 == 0) for i in range(n)]
    for ext, loader in (("json", lambda b: json.loads(b.decode("utf-8"))),
                        ("gdr", lambda b: msgpack.unpackb(b, raw=False, strict_map_key=False))):
        path = f"{d}/out{suffix}.{ext}"
        try:
            data = loader(open(path, "rb").read())
        except Exception as e:
            check(False, f"{path} parses ({e})")
            continue
        check(True, f"{path} parses as valid {'JSON' if ext == 'json' else 'MessagePack'}")
        inputs = data.get("inputs", [])
        got = [(x["frame"], x["down"]) for x in inputs]
        check(got == expected, f"{path}: all {n} inputs match (frame + press/release)")
        check(all(x["btn"] == 1 and x["2p"] is False for x in inputs), f"{path}: button 1, player 1 on every input")
        check(data["level"]["id"] == 128 and data["level"]["name"] == name, f"{path}: level id/name (with quotes, backslash, unicode, newline) intact")
        check(abs(data["gameVersion"] - 2.2091) < 1e-9 and data["framerate"] == 240.0, f"{path}: gameVersion 2.2091, framerate 240")
        check(abs(data["duration"] - expected[-1][0] / 240.0) < 1e-3, f"{path}: duration matches last input")

print(f"\n{'ALL PASSED' if not fails else 'FAILED'}: {fails} failure(s)")
sys.exit(1 if fails else 0)
