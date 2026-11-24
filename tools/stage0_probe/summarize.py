#!/usr/bin/env python3
"""Markdown tables from the stage-0 result_*.json files.  usage: summarize.py <out-dir>"""
import json, sys, glob, os

d = sys.argv[1]
R = {os.path.basename(p)[7:-5]: json.load(open(p)) for p in sorted(glob.glob(os.path.join(d, "result_*.json")))}


def g(o, *k):
    for x in k:
        if o is None:
            return None
        o = o.get(x) if isinstance(o, dict) else None
    return o


def f(x, n=1):
    return "-" if x is None else (f"{x:.{n}f}" if isinstance(x, (int, float)) else str(x))


print("### Pair streaming\n")
print("| run | ok | fps L | fps R | pairs/s (5 ms) | SOE L-R median / p95 / max abs (ms) | interval std L (ms) | max interval L (ms) | long intervals L/R | latency L median / p95 (ms) | exposure L (ms) |")
print("|---|---|---|---|---|---|---|---|---|---|---|")
for n, o in R.items():
    if o.get("test") != "pair":
        continue
    s = o.get("stats") or {}
    soe = s.get("phys_SOE_abs_ms") or {}
    print(f"| {n} | {o.get('ok')} {o.get('error') or o.get('exception') or ''} | {f(g(s,'lens_L_images','fps'),2)} | {f(g(s,'lens_R_images','fps'),2)} | "
          f"{f(s.get('pair_rate_fps'),2)} | {f(soe.get('median'),3)} / {f(soe.get('p95'),3)} / {f(soe.get('max'),3)} | "
          f"{f(g(s,'phys_L_intervals','interval_ms_std'),3)} | {f(g(s,'phys_L_intervals','interval_ms_max'),2)} | "
          f"{g(s,'lens_L_images','long_intervals_gt_1_5x')}/{g(s,'lens_R_images','long_intervals_gt_1_5x')} | "
          f"{f(g(s,'latency_img_L_ms','median'))} / {f(g(s,'latency_img_L_ms','p95'))} | {f(g(s,'exposure_L_ms','median'),2)} |")

print("\n### Encoder\n")
print("| run | encoder | ok | input fps | output fps | dropped | latency median / p95 (ms) | bitrate set / achieved (Mbps) |")
print("|---|---|---|---|---|---|---|---|")
for n, o in R.items():
    if o.get("test") != "encode":
        continue
    print(f"| {n} | {o.get('encoder')} | {o.get('ok')} {o.get('error') or ''} | {f(o.get('input_fps'),2)} | {f(o.get('output_fps_over_run'),2)} | {o.get('dropped_frames')} | "
          f"{f(g(o,'encode_latency_ms','median'))} / {f(g(o,'encode_latency_ms','p95'))} | {f((o.get('bitrate') or 0)/1e6,0)} / {f(o.get('achieved_bitrate_mbps'),1)} |")

for n, o in R.items():
    if o.get("test") in ("still_reconfig", "still_combo", "still_jpeg_only", "focus"):
        print(f"\n### {n}\n\n```json")
        oo = dict(o)
        if "stream_stats_during_stills" in oo:
            s = oo.pop("stream_stats_during_stills")
            oo["stream_during_stills_summary"] = {
                "fps_L": g(s, "lens_L_images", "fps"), "fps_R": g(s, "lens_R_images", "fps"),
                "pairs_per_s": s.get("pair_rate_fps"), "max_interval_L_ms": g(s, "lens_L_images", "interval_ms_max")}
        print(json.dumps(oo, indent=1)[:6000])
        print("```")
