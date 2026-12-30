#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build a v2.4 display ICC from measured xy or a normalized QDCM XML subset.

Use --xy Rx Ry Gx Gy Bx By Wx Wy (positive x,y with x+y <= 1) or UTF-8 XML.
Mode name="..." contains Calibration, which may also stand alone.
PrimaryRed, PrimaryGreen, PrimaryBlue, WhitePoint accept x y text, attributes or children.
Optional PCC maps linear input RGB to panel RGB (nine row-major floats).
Only include active PCC absent from measurements.
Negative panel drives need clipping, outside this linear model. Gamma or GC/IGC
replaces sRGB. Supply 2..32767 uniform normalized device-to-linear samples
(shared or R/G/B children). Normalize vendor direction and scaling first.
"""
import argparse
import datetime
import math
import xml.etree.ElementTree as ET
from pathlib import Path
from struct import pack, unpack

SRGB = ((.64, .33), (.30, .60), (.15, .06))
P3 = ((.68, .32), (.265, .69), (.15, .06))
D65 = (.3127, .329)
D50 = (.9642, 1., .8249)  # ICC PCS
BRADFORD = ((.8951, .2664, -.1614), (-.7502, 1.7135, .0367), (.0389, -.0685, 1.0296))
IDENTITY = (1, 0, 0, 0, 1, 0, 0, 0, 1)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def dot(a, b):
    return sum(x*y for x, y in zip(a, b))


def mul(a, b):
    return [[dot(row, col) for col in zip(*b)] for row in a]


def inverse(m, tolerance=1e-10):
    a, b, c = m
    def cross(u, v):
        return [u[i-2]*v[i-1] - u[i-1]*v[i-2] for i in range(3)]
    adj = cross(b, c), cross(c, a), cross(a, b)
    det = dot(a, adj[0])
    require(abs(det) > tolerance, "singular matrix")
    return [[x/det for x in row] for row in zip(*adj)]


def xy(v):
    return v[0]/sum(v), v[1]/sum(v)


def model(points, pcc):
    for x, y in points:
        require(x > 0 and y > 0 and x+y <= 1, "invalid xy")
    *rgb, (x, y) = points
    native = (x/y, 1, (1-(x+y))/y)
    basis = list(zip(*[(x, y, 1-(x+y)) for x, y in rgb]))
    scales = [dot(r, native) for r in inverse(basis)]
    require(min(scales) > 0, "white outside gamut")
    panel = [[a*b for a, b in zip(row, scales)] for row in basis]
    require(len(pcc) == 9 and all(math.isfinite(v) for v in pcc), "invalid PCC")
    m = mul(panel, [pcc[i:i+3] for i in range(0, 9, 3)])
    white = list(map(sum, m))
    require(min(white) > 0 and all(math.isfinite(v) for v in white), "invalid PCC white")
    m = [[v/white[1] for v in row] for row in m]
    inverse(m)
    require(all(x > 0 and y > 0 and z >= 0 for x, y, z in zip(*m)), "invalid PCC primaries")
    require(min(pcc) >= 0, "negative PCC panel drive")
    w = list(map(sum, m))
    require(all(dot(r, w) > 0 for r in BRADFORD), "invalid cone response")
    scaled = [[v*dot(r, D50)/dot(r, w) for v in r] for r in BRADFORD]
    return m, mul(inverse(BRADFORD), scaled)


def numbers(node):
    if len(node) or node.attrib:
        require(node.tag.startswith("Primary") or node.tag == "WhitePoint", "unexpected coordinates")
        coords = node.attrib or {v.tag: v.text or "" for v in node}
        require(set(coords) == {"x", "y"} and len(node)+len(node.attrib) == 2, "expected x and y")
        return [float(coords[k]) for k in "xy"]
    return list(map(float, (node.text or "").replace(",", " ").split()))


def modes(path):
    with path.open("rb") as f:
        data = f.read(4194305)
    require(len(data) <= 4194304 and b"\0" not in data and b"<!DOCTYPE" not in data,
            "expected UTF-8 XML up to 4 MiB without DTD")
    root = ET.fromstring(data.decode("utf-8-sig"))
    if root.tag == "Calibration":
        return {"default": root}
    result = {}
    for node in root.iter("Mode"):
        names = [v for k, v in node.items() if k.lower() == "name"]
        names.extend(v.text or "" for v in node if v.tag.lower() == "name")
        require(len(names) == 1, "missing or ambiguous mode name")
        name = names[0].strip()
        require(name and name not in result, "missing or duplicate mode name")
        result[name] = node
    require(result, "no Mode or Calibration")
    return result


def calibration(node):
    if node.tag == "Mode":
        require(all(v.tag in {"Name", "Calibration"} for v in node), "unsupported mode fields")
        require(len(node.findall("Calibration")) == 1, "expected one Calibration")
        node = node.find("Calibration")
    fields = {v.tag: v for v in node}
    keys = ("PrimaryRed", "PrimaryGreen", "PrimaryBlue", "WhitePoint")
    require(len(fields) == len(node) and fields.keys() >= set(keys), "missing or duplicate fields")
    points = [numbers(fields.pop(k)) for k in keys]
    pcc = numbers(fields.pop("PCC")) if "PCC" in fields else IDENTITY
    require(len(fields) <= 1 and fields.keys() <= {"GC", "IGC", "Gamma"}, "unsupported calibration")
    if not fields:
        return points, pcc, None
    lut = next(iter(fields.values()))
    if lut.tag == "Gamma":
        gamma, = numbers(lut)
        return points, pcc, gamma
    if len(lut):
        require(not lut.attrib and len(lut) == 3 and {v.tag for v in lut} == set("RGB"), "expected R G B")
        return points, pcc, tuple(numbers(lut.find(k)) for k in "RGB")
    return points, pcc, numbers(lut)


def curve(response):
    if isinstance(response, float):
        require(1 <= response*256 <= 65535, "gamma outside u8Fixed8")
        return pack(">4sIIH", b"curv", 0, 1, round(response*256))
    if response is None:
        response = [x/12.92 if x <= .04045 else ((x+.055)/1.055)**2.4
                    for x in (i/4095 for i in range(4096))]
    require(2 <= len(response) <= 32767 and response[0] == 0 and response[-1] == 1
            and all(a <= b for a, b in zip(response, response[1:])), "expected normalized LUT with 2..32767 samples")
    return pack(f">4sII{len(response)}H", b"curv", 0, len(response), *(round(v*65535) for v in response))


def fixed(values):
    require(all(-32768 <= v <= 32767.99998 for v in values), "ICC fixed point overflow")
    return b"".join(pack(">i", round(v*65536)) for v in values)


def profile(m, chad, trc, name):
    label = name.encode("ascii", "replace") + b"\0"
    xyz = b"XYZ " + bytes(4)
    tags = {b"desc": pack(">4sII", b"desc", 0, len(label)) + label + bytes(78),
            b"cprt": b"text" + bytes(4) + b"Generated from user data\0",
            b"wtpt": xyz + fixed(D50),
            b"chad": b"sf32" + bytes(4) + b"".join(map(fixed, chad))}
    columns = list(map(fixed, zip(*mul(chad, m))))
    # Limit the encoded PCS 1-norm condition number to 2^10 (ten bits of amplification).
    pcs = [[v/65536 for v in unpack(">3i", col)] for col in columns]
    inv = inverse(pcs, 1e-4)
    def norm(rows):
        return max(sum(map(abs, row)) for row in rows)
    require(norm(pcs)*norm(inv) <= 1024, "ill-conditioned PCS matrix")
    for channel, col, data in zip((b"r", b"g", b"b"), columns, trc):
        tags[channel+b"XYZ"] = xyz + col
        tags[channel+b"TRC"] = data
    header = bytearray(128)
    header[8:24] = b"\x02\x40\0\0mntrRGB XYZ "
    header[24:36] = pack(">6H", *datetime.datetime.now(datetime.timezone.utc).timetuple()[:6])
    header[36:40] = b"acsp"
    header[68:80] = fixed(D50)
    table, payload = pack(">I", len(tags)), bytearray()
    for sig, data in tags.items():
        table += pack(">4sII", sig, 132+12*len(tags)+len(payload), len(data))
        payload.extend(data + bytes(-len(data) % 4))
    result = header + table + payload
    result[:4] = pack(">I", len(result))
    return result


def coverage(poly, target):
    # Clip in CIE xy against the three CCW reference edges.
    def area(p):
        return abs(sum(x*b-y*a for (x, y), (a, b) in zip(p, p[1:]+p[:1])))
    for (x, y), (u, v) in zip(target, target[1:]+target[:1]):
        def side(p):
            return (u-x)*(p[1]-y) - (v-y)*(p[0]-x)
        out = []
        for a, b in zip(poly, poly[1:]+poly[:1]):
            s, t = side(a), side(b)
            if (s < 0) != (t < 0):
                out.append(tuple(i+(j-i)*s/(s-t) for i, j in zip(a, b)))
            if t >= 0:
                out.append(b)
        poly = out
    return 100*area(poly)/area(target)


def inspect(m, white):
    x, y = white
    # McCamy approximation near the Planckian locus.
    n = (x-.3320)/(.1858-y) if y != .1858 else math.inf
    cct = 449*n**3 + 3525*n**2 + 6823.3*n + 5520.33
    poly = [xy(col) for col in zip(*m)]
    estimate = f"{cct:.0f} K" if 2856 <= cct <= 10000 and abs(n) < 1 else "outside estimate range"
    print(f"Native xy {x:g} {y:g}, estimated CCT {estimate}")
    print("White xy delta from D65", (x-D65[0], y-D65[1]), "PCC delta", tuple(
        a-b for a, b in zip(xy(list(map(sum, m))), white)))
    print(f"xy coverage sRGB {coverage(poly, SRGB):.2f}% Display P3 {coverage(poly, P3):.2f}%")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("xml", nargs="?", type=Path)
    parser.add_argument("--list-modes", action="store_true")
    parser.add_argument("--inspect", action="store_true")
    parser.add_argument("--mode")
    parser.add_argument("--xy", nargs=8, type=float)
    parser.add_argument("--pcc", nargs=9, type=float)
    parser.add_argument("--gamma", type=float)
    parser.add_argument("-o", "--output", type=Path)
    args = parser.parse_args()
    try:
        if args.xml:
            require(not args.xy and not args.pcc and args.gamma is None, "choose XML or manual input")
            options = modes(args.xml)
            if args.list_modes:
                return print(*options, sep="\n")
            mode = args.mode or (next(iter(options)) if len(options) == 1 else None)
            require(mode in options, "choose --mode from --list-modes")
            points, pcc, response = calibration(options[mode])
        else:
            require(args.xy and not args.mode and not args.list_modes, "provide XML or --xy")
            points = list(zip(args.xy[::2], args.xy[1::2]))
            pcc, response = args.pcc or IDENTITY, args.gamma
        m, chad = model(points, pcc)
        trc = tuple(map(curve, response)) if isinstance(response, tuple) else (curve(response),)*3
        require(args.inspect or args.output, "provide --output or --inspect")
        data = profile(m, chad, trc, args.output.stem if args.output else "preview")
        if args.inspect:
            inspect(m, points[-1])
        if args.output:
            with args.output.open("xb") as f:
                f.write(data)
    except (ValueError, OSError, ArithmeticError, ET.ParseError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
