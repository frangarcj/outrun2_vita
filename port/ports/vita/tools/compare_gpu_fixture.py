#!/usr/bin/env python3
"""Compare an actual Vita3K GPU screenshot against the synthetic CPU fixture.

Requires Pillow on the host. No retail data is read by this check.
"""
import argparse
import json
from pathlib import Path
from PIL import Image, ImageChops, ImageStat, ImageFilter


def comparison_metrics(reference, target, edge_tolerance=0):
    if reference.size != target.size or edge_tolerance not in (0, 1):
        raise ValueError("Comparison needs equal dimensions and 0/1 edge tolerance")
    diff = ImageChops.difference(reference, target)
    stats = ImageStat.Stat(diff)
    raw = diff.tobytes()
    bad = sum(max(raw[i:i+3]) > 16 for i in range(0, len(raw), 3)) / (reference.width * reference.height)
    global_pass = max(stats.mean) < 1 and bad < 0.01
    result = {"mean_rgb_error": stats.mean, "rms_rgb_error": stats.rms,
              "pixels_over_16_error_fraction": bad, "global_threshold_passed": global_pass,
              "edge_tolerance": edge_tolerance, "passed": global_pass}
    if edge_tolerance:
        # The resampled reference already has a bilinear transition. Allow
        # one adjacent output pixel around that boundary, keeping interiors
        # and every explicit point probe strict. Never mask from the GPU image.
        mask = Image.new("L", reference.size)
        px = reference.load()
        for y in range(reference.height):
            for x in range(reference.width):
                neighbours = ((max(x-1,0),y),(min(x+1,reference.width-1),y),
                              (x,max(y-1,0)),(x,min(y+1,reference.height-1)))
                if any(max(abs(px[x,y][k]-px[a,b][k]) for k in range(3)) > 16 for a,b in neighbours):
                    mask.putpixel((x,y),255)
        mask = mask.filter(ImageFilter.MaxFilter(3))
        interior = ImageStat.Stat(diff, ImageChops.invert(mask))
        count = interior.count[0]
        peak = max(hi for lo,hi in interior.extrema) if count else 256
        result.update(interior_mean_rgb_error=interior.mean if count else None, interior_max_error=peak,
                      boundary_fraction=ImageStat.Stat(mask).mean[0]/255,
                      passed=bool(count) and peak <= 2 and max(interior.mean) < 0.1)
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("reference", type=Path)
    ap.add_argument("screenshot", type=Path)
    ap.add_argument("--report", type=Path)
    ap.add_argument("--edge-tolerance", type=int, choices=(0, 1), default=0, help="Optional one output-pixel tolerance around reference boundaries; interiors remain strict")
    args = ap.parse_args()
    cpu = Image.open(args.reference).convert("RGB")
    gpu = Image.open(args.screenshot).convert("RGB")
    if cpu.size != (640, 480) or gpu.size != (960, 544):
        raise ValueError("Expected the 640x480 reference and a native 960x544 GPU screenshot")
    colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0), (255, 0, 255), (0, 255, 255)]
    probes = [(58 + f * 104, 76, c) for f, c in enumerate(colors)]
    probes += [(78, 226, (255, 0, 0)), (190, 226, (0, 255, 0)), (265, 226, (16, 16, 16)),
               (382, 226, (128, 0, 127)), (495, 226, (0, 255, 255)), (570, 226, (16, 16, 16))]
    probes += [(78, 376, (255, 0, 0)), (230, 376, (16, 16, 16)),
               (382, 376, (16, 16, 16)), (534, 376, (255, 255, 0))]
    probes += [(78, 454, (255, 0, 0)), (230, 454, (0, 0, 255)),
               (382, 454, (136, 0, 119)), (534, 454, (128, 0, 127))]
    probes += [(78, 148, (32, 224, 96)), (230, 148, (16, 32, 175)),
               (382, 148, (128, 128, 255)), (534, 148, (64, 128, 191))]
    probes += [(78, 302, (136, 0, 119)), (230, 302, (128, 0, 127)),
               (382, 302, (0, 0, 255)), (534, 302, (0, 0, 255))]
    probes += [(628, 296, (0, 255, 0)), (628, 320, (0, 255, 0))]
    probes += [(78, 16, (0, 0, 255)), (230, 16, (0, 255, 0))]
    probes += [(348, 16, (128, 0, 127)), (416, 16, (0, 0, 255)), (534, 16, (0, 255, 0))]
    probes += [(42 + i * 78, 170, c) for i, c in enumerate([(255,0,0),(0,255,0),(32,64,224),(32,64,224),(255,255,0),(0,255,255),(16,16,16),(255,0,255)])]
    probes += [(42,280,(16,16,16)),(135,280,(0,255,0)),(105,280,(16,16,16)),(198,280,(255,0,0)),(276,280,(255,0,0))]
    probes += [(42+i*78+(15 if i==6 else 0),430,c) for i,c in enumerate([(255,0,0),(255,255,255),(0,255,0),(128,0,127),(0,255,255),(255,0,255),(0,255,255),(255,255,0)])]
    probes += [(495,430,(16,16,16))]
    probes += [(42+i*78,322,(0,255,0) if i==1 else (255,0,0)) for i in range(3)]
    probes += [(280,322,(255,0,0)),(346,322,(0,255,0)),(356,322,(16,16,16)),(398,322,(0,0,255)),
               (456,322,(255,255,0)),(461,322,(16,16,16)),(504,322,(16,16,16)),(2,322,(255,0,255)),
               (554,316,(255,0,0)),(566,316,(0,255,0)),(554,328,(0,0,255)),(566,328,(255,255,0)),(608,322,(255,255,255))]
    probes += [(639,322,(16,16,16)),(528,322,(16,16,16)),(304,322,(255,255,0)),(310,322,(16,16,16)),(590,322,(255,0,0))]
    probes += [(482,322,(0,0,0))]
    probes += [(252,356,(255,0,0)),(332,356,(255,0,0)),(412,356,(0,255,0))]
    failures = []
    for x, y, expected in probes:
        reference = cpu.getpixel((x, y))
        actual = gpu.getpixel((117 + int((x + 0.5) * 725 / 640), int((y + 0.5) * 544 / 480)))
        if max(abs(reference[k] - expected[k]) for k in range(3)) > 1 or max(abs(actual[k] - expected[k]) for k in range(3)) > 2:
            failures.append({"point": [x, y], "expected": expected, "reference": reference, "gpu": actual})
    result = comparison_metrics(cpu.resize((725, 544), Image.Resampling.BILINEAR), gpu.crop((117, 0, 842, 544)), args.edge_tolerance)
    result.update(passed=result["passed"] and not failures, probes=len(probes), failures=failures,
                  reference=str(args.reference), gpu_screenshot=str(args.screenshot),
                  scope="Synthetic native GXM bridge only; no full-game or physical hardware claim")
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
