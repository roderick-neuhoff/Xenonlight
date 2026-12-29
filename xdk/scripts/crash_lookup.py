"""Finds the functions behind the addresses of a crash report.

    python xdk/scripts/crash_lookup.py crash.txt [moonlight.map]

crash.txt is the log a crash leaves in the app's moonlight folder; any text with
its "CRASH:" or "BUG:" lines works. The map has to be from the very same build:
xdk/build has the one from the last build here, releases have theirs attached.
"""
import bisect
import os
import re
import sys

LAST_BUILD = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "moonlight.map")
MAX_FUNCTION = 0x20000   # further from the last symbol than this isn't in that function


def load_map(path):
    """The link time and the functions: sorted addresses, and address -> [name (object)]."""
    build, functions = None, {}
    with open(path, encoding="latin-1") as f:
        for line in f:
            m = re.match(r"\s*Timestamp is ([0-9a-f]+)", line)
            if m:
                build = m.group(1).rjust(8, "0")
            m = re.match(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{8})\s+f\s+(?:i\s+)?(\S+)", line)
            if m:
                name = re.sub(r"^\?(\w+)@.*", r"\1", m.group(1))    # C++ decoration
                functions.setdefault(int(m.group(2), 16), []).append(f"{name} ({m.group(3)})")
    return build, sorted(functions), functions


def describe(address, starts, functions):
    i = bisect.bisect_right(starts, address) - 1
    if i < 0 or address - starts[i] > MAX_FUNCTION:
        return "not in the app (the system, or a damaged pointer)"
    names = functions[starts[i]]      # several if the linker merged identical functions
    more = f" and {len(names) - 1} identical" if len(names) > 1 else ""
    return f"{names[0]} + 0x{address - starts[i]:x}{more}"


def addresses(line):
    """The code addresses of a report line. A return address may be just past the end of
    the function (after a call that never returns), so those are looked up one instruction back."""
    m = re.search(r"\b(?:CRASH|BUG): at (\w{8}) lr (\w{8}) ctr (\w{8})", line)
    if m:
        return [("at", m.group(1), 0), ("called from", m.group(2), 4)]
    m = re.search(r"\b(?:CRASH|BUG): calls((?: [0-9a-f]{8})+)", line)
    return [("called from", a, 4) for a in m.group(1).split()] if m else []


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    build, starts, functions = load_map(sys.argv[2] if len(sys.argv) == 3 else LAST_BUILD)
    found = False
    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        for line in f:
            if "CRASH:" not in line and "BUG:" not in line:
                continue
            found = True
            print(line.rstrip())
            m = re.search(r", build ([0-9a-f]{8})", line)
            if m and m.group(1) != build:
                sys.exit(f"The map is from another build ({build}).")
            for what, address, back in addresses(line):
                print(f"    {what:12}{address}  {describe(int(address, 16) - back, starts, functions)}")
    if not found:
        sys.exit("No crash report in this file.")


if __name__ == "__main__":
    main()
