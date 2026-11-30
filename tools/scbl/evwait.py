#!/usr/bin/env python3
"""Who waits for whom: a report of an event trace (SCBL_PROFILE + L3+R3 -> logs/events_<n>.txt).

  tools/scbl/evwait.py events_123.txt [--top 25] [--thread NAME]

The trace (runtime/src/threads.cpp evtrace_*): "T id core prio name" per guest thread, then "ns kind thread object lr":
W a wait begins (object, the waiting code's lr), w it ends, S a signal (object, the signalling code's lr), other kinds
are counted only. Each wait is paired with its end, and the last signal of the same object before that end, made by
another thread, names who it waited for. Reported per waiting thread: its share of the trace spent waiting, and the
objects / waking threads / call sites behind most of that time.
"""
import argparse
import bisect
from collections import defaultdict


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("trace")
    ap.add_argument("--top", type=int, default=12)
    ap.add_argument("--thread", help="only threads whose name holds this")
    a = ap.parse_args()

    names, cores = {}, {}
    events = []
    with open(a.trace, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            p = line.split()
            if p[0] == "T":
                names[p[1]] = " ".join(p[4:]) or p[1]
                cores[p[1]] = p[2]
                continue
            if len(p) < 5:
                continue
            events.append((int(p[0]), p[1], p[2], p[3], p[4]))
    if not events:
        print("no events")
        return
    events.sort()
    t0, t1 = events[0][0], events[-1][0]
    span = max(t1 - t0, 1)

    signals = defaultdict(list)  # object -> [(ns, thread, lr)]
    for ns, kind, th, obj, lr in events:
        if kind == "S":
            signals[obj].append((ns, th, lr))
    sig_times = {o: [s[0] for s in v] for o, v in signals.items()}

    open_wait = {}
    waited = defaultdict(int)                       # thread -> ns
    by_cause = defaultdict(lambda: defaultdict(int))  # thread -> (obj, waker, lr) -> ns
    counts = defaultdict(int)
    kinds = defaultdict(int)
    for ns, kind, th, obj, lr in events:
        kinds[kind] += 1
        if kind == "W":
            open_wait[th] = (ns, obj, lr)
        elif kind == "w" and th in open_wait:
            start, wobj, wlr = open_wait.pop(th)
            d = ns - start
            waited[th] += d
            counts[th] += 1
            waker = "?"
            ts = sig_times.get(wobj)
            if ts:
                i = bisect.bisect_right(ts, ns) - 1
                while i >= 0 and signals[wobj][i][1] == th:
                    i -= 1
                if i >= 0 and signals[wobj][i][0] >= start - 1_000_000:
                    waker = signals[wobj][i][1]
            by_cause[th][(wobj, waker, wlr)] += d

    print("trace %.2f s, %d events (%s)" % (span / 1e9, len(events),
          ", ".join("%s %d" % (k, n) for k, n in sorted(kinds.items()))))
    print()
    for th in sorted(waited, key=lambda t: -waited[t]):
        name = names.get(th, th)
        if a.thread and a.thread not in name:
            continue
        print("%-40s c%s  waits %5.1f%% of the trace in %d waits" % (name[:40], cores.get(th, "?"),
              100.0 * waited[th] / span, counts[th]))
        causes = sorted(by_cause[th].items(), key=lambda kv: -kv[1])[: a.top]
        for (obj, waker, lr), d in causes:
            if d * 100 < span * 0.5:  # below 0.5% of the trace
                break
            print("    %5.1f%%  object %s  woken by %-34s at lr %s" % (100.0 * d / span, obj,
                  names.get(waker, waker)[:34], lr))
        print()


if __name__ == "__main__":
    main()
