#!/usr/bin/env python3
"""Command-line client of the fork's command port (src/fork/commandserver.cpp).

The fork's Kdenlive listens on the named pipe \\\\.\\pipe\\kdenlive-fork while it runs.
Every command acts on the project open in that window, unsaved changes included,
and every change is one step in its undo history (Ctrl+Z works).

    kdctl.py state                         project, tracks with clips, guides, bin clips
    kdctl.py guides                        the guides of the open timeline
    kdctl.py add_clip url=C:/x/a.mp4 folder=goblin    a media file into the bin (the folder is made if missing)
    kdctl.py ai bin=ID mode=denoise        an "AI ses" job: denoise, vocals, stems, subtitles, declick, loudness [target=-14]
    kdctl.py delete_between 1 2            ripple delete between the guides named "1" and "2"
    kdctl.py delete_between 1 2 ripple=false    same, but leave the gap
    kdctl.py seek position=250
    kdctl.py cut position=250 [clip=ID]    without clip: every track
    kdctl.py move clip=ID position=100 [track=ID]
    kdctl.py trim clip=ID length=50 [edge=start]
    kdctl.py delete clip=ID
    kdctl.py insert bin=ID track=ID position=0
    kdctl.py mix clip=ID
    kdctl.py add_guide position=100 name=3
    kdctl.py remove_guide position=100
    kdctl.py undo | redo | save | reload | ping

A position is a frame number. To give a guide instead, write g:NAME, as in
`seek position=g:2`. Ids come from `state`. The reply is printed as JSON; the
exit code is 0 when "ok" is true.
"""
import json
import sys
import time

PIPE = r"\\.\pipe\kdenlive-fork"

# Arguments that are always text, never a number
TEXT_KEYS = {"name", "edge", "mode", "url", "folder"}


def value_of(key, text):
    if text.startswith("g:"):
        return text[2:]
    if key in TEXT_KEYS:
        return text
    try:
        return json.loads(text)
    except ValueError:
        return text


def send(request, pipe=PIPE):
    for attempt in range(20):
        try:
            handle = open(pipe, "r+b", buffering=0)
            break
        except FileNotFoundError:
            raise SystemExit("The fork's Kdenlive is not running (no pipe %s)." % pipe)
        except OSError:
            # All pipe instances busy: another client is talking
            time.sleep(0.1)
    else:
        raise SystemExit("The command port is busy.")
    with handle:
        handle.write((json.dumps(request) + "\n").encode("utf-8"))
        data = b""
        while not data.endswith(b"\n"):
            chunk = handle.read(65536)
            if not chunk:
                break
            data += chunk
    return json.loads(data.decode("utf-8"))


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    request = {"cmd": argv[0]}
    rest = argv[1:]
    if argv[0] == "delete_between":
        names = [a for a in rest if "=" not in a]
        rest = [a for a in rest if "=" in a]
        if len(names) == 2:
            # Bare words here are guide names, also when they look like numbers
            request["from"], request["to"] = names
        elif names:
            raise SystemExit("delete_between takes two guide names, or from=… to=…")
    for argument in rest:
        if "=" not in argument:
            raise SystemExit("Expected key=value, got %r" % argument)
        key, text = argument.split("=", 1)
        request[key] = value_of(key, text)
    reply = send(request)
    sys.stdout.reconfigure(encoding="utf-8")
    print(json.dumps(reply, ensure_ascii=False, indent=1))
    return 0 if reply.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
