#!/usr/bin/env python3
"""Aggregate the ambient-cull census from a device log.

With PES17_TESTING_AMBIENT_CULL on, the renderer logs every 600 swaps:

    renderer: ambient cull last 600 swaps: culled ...; N candidate draws
        unculled, M census tuples
    renderer: ambient census overflow: N candidate draws past the K-tuple cap
    renderer: ambient census top tuples (vs/ps/indices):
        VS/PS/COUNT xDRAWS (cCOLOUR dDEPTHONLY iINDEXED) ...

Newer builds split a tuple by indexed-ness and say so with an i1/i0
suffix on the tuple (accepted after the index count, after the draw
count, or after the parenthesised split); older logs have no suffix,
so indexed-ness is inferred only when the split is pure (i == draws
or i == 0). A mixed old tuple stays ambiguous and can never be
admitted from that log alone.

Rates are weighted over every 600-swap window in the log (total draws
/ (600 * windows)), not averaged over the windows a tuple happened to
make the top list in, so a tuple missing from a window counts as zero
there and its rate is a lower bound when that window's list was
truncated or the census overflowed. Both are flagged.

Nothing is admitted automatically. A C++ Fingerprint line is printed
only for a tuple named explicitly with --admit, with the category the
caller verified on device; denylisted tuples (the ball, the interface
sprite shader, the crowd shaders -- ambient_cull.h's Denylisted) are
refused even then.

    python3 tools/ambient_census.py game.log
    python3 tools/ambient_census.py game.log \\
        --admit 0123456789ABCDEF/FEDCBA9876543210/1234i1=staff
    python3 tools/ambient_census.py --self-test
"""
import argparse
import re
import sys
from dataclasses import dataclass, field

WINDOW_SWAPS = 600
CATEGORIES = {"cameraman": "Cameraman", "staff": "Staff",
              "bill": "Bill", "board": "Bill", "flag": "Flag"}

SUMMARY = re.compile(
    r"ambient cull last (?P<swaps>\d+) swaps: culled (?P<colour>\d+) colour, "
    r"(?P<depth>\d+) depth-only \((?P<indices>\d+) indices; "
    r"cameraman (?P<cameraman>\d+), staff (?P<staff>\d+), "
    r"bill (?P<bill>\d+), flag (?P<flag>\d+); "
    r"max (?P<max>\d+)/frame, (?P<refused>\d+) refused by the frame cap\); "
    r"(?P<candidate>\d+) candidate draws unculled, (?P<tuples>\d+) census tuples"
    r"(?P<capped> \(census capped[^)]*\))?")
# The same line, if its culled detail ever changes shape: the window and
# its candidate/tuple counts are what the aggregation needs.
SUMMARY_LOOSE = re.compile(
    r"ambient cull last (?P<swaps>\d+) swaps:.*?"
    r"(?P<candidate>\d+) candidate draws unculled, (?P<tuples>\d+) census tuples"
    r"(?P<capped> \(census capped[^)]*\))?")
OVERFLOW = re.compile(
    r"ambient census overflow: (?P<draws>\d+) candidate draws past the "
    r"(?P<cap>\d+)-tuple cap")
CENSUS = re.compile(r"ambient census top tuples \(vs/ps/indices\):(?P<items>.*)")
# One tuple. The i1/i0 suffix is accepted in any of the places a build
# might put it; without it the (c d i) split is all there is.
TUPLE = re.compile(
    r"(?P<vs>[0-9A-Fa-f]{16})/(?P<ps>[0-9A-Fa-f]{16})/(?P<count>\d+)"
    r"(?:/?i(?P<suffix_count>[01]))?"
    r"\s+x(?P<draws>\d+)(?:\s*i(?P<suffix_draws>[01]))?"
    r"\s*\(c(?P<colour>\d+)\s+d(?P<depth>\d+)\s+i(?P<indexed>\d+)\)"
    r"(?:\s*i(?P<suffix_split>[01]))?")


def denylisted(vs, ps, count):
    """ambient_cull.h's Denylisted, as far as a census tuple can show it."""
    if count == 4020 and vs in (0x5867DE0B52B6EFCE, 0xEA544757ADDA275A):
        return "ball"
    if ps in (0xB401ACD7DE3D19F7, 0xD0C7E9595FC160B9):
        return "interface/crowd composite shader"
    if (ps >> 40) in (0xB4BBEA, 0x70F64A, 0x4934EC) or (ps >> 32) == 0xAB28D67A:
        return "crowd shader"
    return None


@dataclass
class Window:
    candidate: int = 0
    tuples_named: int = None      # census tuples the summary counted
    overflow_draws: int = 0
    capped: bool = False
    listed: int = 0               # tuples the top list actually printed
    has_census: bool = False

    @property
    def truncated(self):
        return self.tuples_named is not None and self.listed < self.tuples_named


@dataclass
class Tuple:
    vs: int
    ps: int
    count: int
    indexed: object               # True, False, or None (mixed, old log)
    draws: int = 0
    colour: int = 0
    depth: int = 0
    indexed_draws: int = 0
    windows_seen: set = field(default_factory=set)
    flags: set = field(default_factory=set)

    @property
    def key(self):
        return (self.vs, self.ps, self.count, self.indexed)

    def label(self):
        suffix = "i?" if self.indexed is None else ("i1" if self.indexed else "i0")
        return "%016X/%016X/%d%s" % (self.vs, self.ps, self.count, suffix)


@dataclass
class Census:
    windows: list = field(default_factory=list)
    tuples: dict = field(default_factory=dict)
    culled: dict = field(default_factory=lambda: {
        "colour": 0, "depth": 0, "indices": 0, "cameraman": 0,
        "staff": 0, "bill": 0, "flag": 0, "refused": 0, "max": 0})
    warnings: list = field(default_factory=list)

    @property
    def frames(self):
        return WINDOW_SWAPS * len(self.windows)

    def per_frame(self, draws):
        return draws / self.frames if self.frames else 0.0


def parse_lines(lines, census=None):
    census = census or Census()
    window = None
    for line in lines:
        m = SUMMARY.search(line) or SUMMARY_LOOSE.search(line)
        if m:
            if int(m.group("swaps")) != WINDOW_SWAPS:
                census.warnings.append(
                    "summary window is %s swaps, not %d; rates still use %d"
                    % (m.group("swaps"), WINDOW_SWAPS, WINDOW_SWAPS))
            window = Window(candidate=int(m.group("candidate")),
                            tuples_named=int(m.group("tuples")),
                            capped=bool(m.group("capped")))
            census.windows.append(window)
            for name in census.culled if "colour" in m.groupdict() else ():
                value = int(m.group(name))
                census.culled[name] = (max(census.culled[name], value)
                                       if name == "max" else
                                       census.culled[name] + value)
            continue
        m = OVERFLOW.search(line)
        if m:
            if window is None:
                window = Window()
                census.windows.append(window)
            window.overflow_draws += int(m.group("draws"))
            window.capped = True
            continue
        m = CENSUS.search(line)
        if not m:
            continue
        if window is None or window.has_census:
            window = Window()
            census.windows.append(window)
        window.has_census = True
        index = len(census.windows) - 1
        items = list(TUPLE.finditer(m.group("items")))
        if m.group("items").strip() and not items:
            census.warnings.append("census line with no readable tuple: %s"
                                   % line.strip()[:160])
        window.listed += len(items)
        for item in items:
            add_tuple(census, index, item)
    return census


def add_tuple(census, window_index, m):
    vs, ps = int(m.group("vs"), 16), int(m.group("ps"), 16)
    count, draws = int(m.group("count")), int(m.group("draws"))
    colour, depth = int(m.group("colour")), int(m.group("depth"))
    indexed_draws = int(m.group("indexed"))
    suffixes = {m.group(name) for name in
                ("suffix_count", "suffix_draws", "suffix_split")} - {None}
    flags = set()
    if len(suffixes) > 1:
        flags.add("conflicting i-suffixes")
        indexed = None
    elif suffixes:
        indexed = suffixes.pop() == "1"
        if indexed_draws != (draws if indexed else 0):
            flags.add("i-suffix disagrees with the i split")
    elif indexed_draws == draws:
        indexed = True
    elif indexed_draws == 0:
        indexed = False
    else:
        indexed = None
        flags.add("mixed indexed/non-indexed (old log, no i-suffix)")
    if colour + depth != draws:
        flags.add("c+d != draws")
    if indexed_draws > draws:
        flags.add("i > draws")
    why = denylisted(vs, ps, count)
    if why:
        flags.add("DENYLISTED (%s)" % why)
    key = (vs, ps, count, indexed)
    entry = census.tuples.get(key)
    if entry is None:
        entry = census.tuples[key] = Tuple(vs, ps, count, indexed)
    entry.draws += draws
    entry.colour += colour
    entry.depth += depth
    entry.indexed_draws += indexed_draws
    entry.windows_seen.add(window_index)
    entry.flags |= flags


ADMIT = re.compile(
    r"^(?P<vs>[0-9A-Fa-f]{16})/(?P<ps>[0-9A-Fa-f]{16})/(?P<count>\d+)"
    r"(?:/?i(?P<indexed>[01]))?=(?P<category>[A-Za-z]+)$")


def resolve_admissions(census, specs):
    """(snippet lines, errors). Only tuples named here, never inferred."""
    lines, errors = [], []
    for spec in specs:
        m = ADMIT.match(spec.strip())
        if not m or m.group("category").lower() not in CATEGORIES:
            errors.append("--admit %r: want VS/PS/COUNT[i0|i1]=%s"
                          % (spec, "|".join(sorted(CATEGORIES))))
            continue
        vs, ps = int(m.group("vs"), 16), int(m.group("ps"), 16)
        count = int(m.group("count"))
        want = None if m.group("indexed") is None else m.group("indexed") == "1"
        matches = [t for t in census.tuples.values()
                   if (t.vs, t.ps, t.count) == (vs, ps, count)
                   and (want is None or t.indexed is want)]
        if not matches:
            errors.append("--admit %s: tuple not in the census; not emitted" % spec)
            continue
        if len(matches) > 1:
            errors.append("--admit %s: matches %s; name i0 or i1 explicitly"
                          % (spec, ", ".join(t.label() for t in matches)))
            continue
        entry = matches[0]
        if entry.indexed is None:
            errors.append("--admit %s: %s is mixed/ambiguous; a newer log "
                          "with the i1/i0 suffix is needed" % (spec, entry.label()))
            continue
        if any(f.startswith("DENYLISTED") for f in entry.flags):
            errors.append("--admit %s: %s is denylisted; refused"
                          % (spec, entry.label()))
            continue
        if entry.flags:
            errors.append("--admit %s: %s carries flags (%s); refused"
                          % (spec, entry.label(), "; ".join(sorted(entry.flags))))
            continue
        category = CATEGORIES[m.group("category").lower()]
        lines.append(
            "    { 0x%016Xull, 0x%016Xull, %d, %s, Category::%s },"
            "  // %.2f draws/frame over %d window(s), seen in %d"
            % (vs, ps, count, "true" if entry.indexed else "false", category,
               census.per_frame(entry.draws), len(census.windows),
               len(entry.windows_seen)))
    return lines, errors


def report(census, top=None, min_per_frame=0.0):
    out = []
    windows = census.windows
    overflow = [w for w in windows if w.overflow_draws or w.capped]
    truncated = [w for w in windows if w.truncated]
    candidate = sum(w.candidate for w in windows)
    culled = census.culled
    out.append("windows: %d x %d swaps (%d frames); candidate draws unculled "
               "%d (%.2f/frame); culled %d colour, %d depth-only, %d indices "
               "(cameraman %d, staff %d, bill %d, flag %d; max %d/frame, "
               "%d refused by the frame cap)"
               % (len(windows), WINDOW_SWAPS, census.frames, candidate,
                  census.per_frame(candidate), culled["colour"], culled["depth"],
                  culled["indices"], culled["cameraman"], culled["staff"],
                  culled["bill"], culled["flag"], culled["max"],
                  culled["refused"]))
    if overflow:
        out.append("WARNING census overflow in %d/%d window(s), %d candidate "
                   "draws past the cap: tuples first seen after the cap are "
                   "missing or undercounted there"
                   % (len(overflow), len(windows),
                      sum(w.overflow_draws for w in windows)))
    if truncated:
        out.append("note: top list truncated in %d/%d window(s) (listed fewer "
                   "tuples than the census held); rates are lower bounds"
                   % (len(truncated), len(windows)))
    for warning in census.warnings:
        out.append("WARNING " + warning)
    entries = sorted(census.tuples.values(), key=lambda t: -t.draws)
    entries = [t for t in entries
               if census.per_frame(t.draws) >= min_per_frame]
    if top is not None:
        entries = entries[:top]
    out.append("%-46s %8s %9s %7s %14s %10s  %s"
               % ("tuple vs/ps/indices", "draws", "draws/fr", "seen",
                  "c/d/i", "indices/fr", "flags"))
    for t in entries:
        seen_frames = WINDOW_SWAPS * len(t.windows_seen)
        out.append("%-46s %8d %9.2f %3d/%-3d %14s %10.0f  %s"
                   % (t.label(), t.draws, census.per_frame(t.draws),
                      len(t.windows_seen), len(windows),
                      "%d/%d/%d" % (t.colour, t.depth, t.indexed_draws),
                      census.per_frame(t.draws) * t.count,
                      "; ".join(sorted(t.flags))))
        if seen_frames and len(t.windows_seen) < len(windows):
            out[-1] += "  (%.2f/fr in seen windows)" % (t.draws / seen_frames)
    if not entries:
        out.append("(no census tuples)")
    return "\n".join(out)


SYNTHETIC = """\
renderer: ambient cull last 600 swaps: culled 0 colour, 0 depth-only (0 indices; cameraman 0, staff 0, bill 0, flag 0; max 0/frame, 0 refused by the frame cap); 6600 candidate draws unculled, 4 census tuples
renderer: ambient census top tuples (vs/ps/indices): AAAAAAAAAAAAAAAA/BBBBBBBBBBBBBBBB/1200 x600 (c600 d0 i600) CCCCCCCCCCCCCCCC/DDDDDDDDDDDDDDDD/900 x300 (c0 d300 i0) EEEEEEEEEEEEEEEE/FFFFFFFFFFFFFFFF/600 x200 (c200 d0 i50) 5867DE0B52B6EFCE/1111111111111111/4020 x600 (c600 d0 i600)
renderer: ambient cull last 600 swaps: culled 0 colour, 0 depth-only (0 indices; cameraman 0, staff 0, bill 0, flag 0; max 0/frame, 0 refused by the frame cap); 4900 candidate draws unculled, 300 census tuples (census capped, overflow counted below)
renderer: ambient census overflow: 123 candidate draws past the 256-tuple cap
renderer: ambient census top tuples (vs/ps/indices): AAAAAAAAAAAAAAAA/BBBBBBBBBBBBBBBB/1200i1 x600 (c600 d0 i600) CCCCCCCCCCCCCCCC/DDDDDDDDDDDDDDDD/900 x300 (c0 d300 i0) i0
"""


def self_test():
    checks = []

    def check(name, ok):
        checks.append((name, bool(ok)))

    census = parse_lines(SYNTHETIC.splitlines())
    check("two windows", len(census.windows) == 2)
    check("overflow flagged", census.windows[1].overflow_draws == 123
          and census.windows[1].capped)
    check("truncation flagged", census.windows[1].truncated
          and not census.windows[0].truncated)
    staff = census.tuples[(0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB, 1200, True)]
    check("old pure + new i1 merge", staff.draws == 1200)
    check("weighted rate", census.per_frame(staff.draws) == 1.0)
    depth = census.tuples[(0xCCCCCCCCCCCCCCCC, 0xDDDDDDDDDDDDDDDD, 900, False)]
    check("old i==0 and suffix-after-split merge", depth.draws == 600)
    mixed = [t for t in census.tuples.values() if t.indexed is None]
    check("mixed old tuple ambiguous", len(mixed) == 1
          and any("mixed" in f for f in mixed[0].flags))
    ball = [t for t in census.tuples.values() if t.count == 4020]
    check("ball denylisted", len(ball) == 1
          and any(f.startswith("DENYLISTED") for f in ball[0].flags))
    text = report(census)
    check("report flags overflow", "WARNING census overflow" in text)
    check("report weighted rate", "1.00" in text)

    lines, errors = resolve_admissions(census, [
        "AAAAAAAAAAAAAAAA/BBBBBBBBBBBBBBBB/1200i1=staff"])
    check("mapped tuple emitted", len(lines) == 1 and not errors
          and "Category::Staff" in lines[0] and ", true," in lines[0])
    lines, errors = resolve_admissions(census, [])
    check("nothing auto-admitted", not lines and not errors)
    lines, errors = resolve_admissions(census, [
        "EEEEEEEEEEEEEEEE/FFFFFFFFFFFFFFFF/600=flag"])
    check("mixed tuple refused", not lines and len(errors) == 1)
    lines, errors = resolve_admissions(census, [
        "5867DE0B52B6EFCE/1111111111111111/4020i1=staff"])
    check("denylisted tuple refused", not lines and len(errors) == 1)
    lines, errors = resolve_admissions(census, [
        "2222222222222222/3333333333333333/100i1=staff"])
    check("absent tuple refused", not lines and len(errors) == 1)
    # Both indexed variants present: a mapping without i0/i1 is ambiguous.
    both = parse_lines([
        "renderer: ambient census top tuples (vs/ps/indices): "
        "4444444444444444/5555555555555555/100i1 x10 (c10 d0 i10) "
        "4444444444444444/5555555555555555/100i0 x10 (c10 d0 i0)"])
    check("census-only log is one window", len(both.windows) == 1)
    lines, errors = resolve_admissions(
        both, ["4444444444444444/5555555555555555/100=board"])
    check("unsuffixed mapping over both variants refused",
          not lines and len(errors) == 1)
    lines, errors = resolve_admissions(
        both, ["4444444444444444/5555555555555555/100i0=board"])
    check("board alias emits Bill, non-indexed",
          len(lines) == 1 and "Category::Bill" in lines[0]
          and ", false," in lines[0])

    failed = [name for name, ok in checks if not ok]
    for name, ok in checks:
        print("%s %s" % ("ok  " if ok else "FAIL", name))
    print("ambient_census self-test: %d checks, %d failures"
          % (len(checks), len(failed)))
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        epilog="A Fingerprint line is printed only for a tuple named with "
               "--admit (repeatable), in the category verified on device; "
               "the census alone never admits anything. Exit status is 2 "
               "when an --admit mapping is refused.")
    parser.add_argument("logs", nargs="*", metavar="LOG",
                        help="device log(s) to aggregate ('-' for stdin)")
    parser.add_argument("--admit", action="append", default=[],
                        metavar="VS/PS/COUNT[i0|i1]=CATEGORY",
                        help="emit a Fingerprint for this verified tuple; "
                             "category is cameraman, staff, bill/board or flag")
    parser.add_argument("--top", type=int, default=None, metavar="N",
                        help="show only the N most-drawn tuples")
    parser.add_argument("--min-per-frame", type=float, default=0.0,
                        metavar="RATE", help="hide tuples below this draws/frame")
    parser.add_argument("--self-test", action="store_true",
                        help="run the synthetic-log self-test and exit")
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if not args.logs:
        parser.error("give at least one LOG, or --self-test")
    census = Census()
    for path in args.logs:
        if path == "-":
            parse_lines(sys.stdin, census)
        else:
            with open(path, errors="replace") as log:
                parse_lines(log, census)
    if not census.windows:
        print("no ambient census windows found "
              "(is PES17_TESTING_AMBIENT_CULL on?)", file=sys.stderr)
        return 1
    print(report(census, top=args.top, min_per_frame=args.min_per_frame))
    lines, errors = resolve_admissions(census, args.admit)
    if lines:
        print("\n// Fingerprint entries for ambient_cull.h's kVerified, "
              "as mapped by hand:")
        for line in lines:
            print(line)
    for error in errors:
        print(error, file=sys.stderr)
    return 2 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
