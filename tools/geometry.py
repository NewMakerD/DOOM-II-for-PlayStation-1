"""geometry: convex subsector polygons for flats and sky ceilings.

The BSP partition lines and the segs of each subsector clip a big box down to the convex area of the
subsector. Vertices of neighbouring polygons that lie on an edge are inserted into it (no T-junctions),
and every edge is also cut where it crosses the 64-unit flat grid, so the renderer can split the
polygon at grid lines of any multiple of 64 without opening cracks between neighbours.
"""
import math

GRID = 64


def clip_halfplane(poly, ox, oy, dx, dy, keep_right=True, eps=1e-7):
    out = []
    n = len(poly)
    if n == 0:
        return out
    scale = math.hypot(dx, dy) or 1.0
    values = []
    for (px, py) in poly:
        c = (dx * (py - oy) - dy * (px - ox)) / scale
        values.append(c if keep_right else -c)
    for i in range(n):
        p, q = poly[i], poly[(i + 1) % n]
        cp, cq = values[i], values[(i + 1) % n]
        p_in = cp <= eps
        q_in = cq <= eps
        if p_in:
            out.append(p)
        if p_in != q_in and abs(cp - cq) > 1e-12:
            a, b, ca, cb = (p, q, cp, cq) if p <= q else (q, p, cq, cp)
            t = ca / (ca - cb)
            out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
    return out


def clean_poly(poly, tol=1e-4):
    out = []
    for p in poly:
        if not out or abs(out[-1][0] - p[0]) > tol or abs(out[-1][1] - p[1]) > tol:
            out.append(p)
    while len(out) > 1 and abs(out[0][0] - out[-1][0]) <= tol and abs(out[0][1] - out[-1][1]) <= tol:
        out.pop()
    changed = True
    while changed and len(out) >= 3:
        changed = False
        for i in range(len(out)):
            a, b, c = out[i - 1], out[i], out[(i + 1) % len(out)]
            cross = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])
            if abs(cross) < 1e-6:
                out.pop(i)
                changed = True
                break
    return out


def poly_area(poly):
    area = 0.0
    for i in range(len(poly)):
        x0, y0 = poly[i]
        x1, y1 = poly[(i + 1) % len(poly)]
        area += x0 * y1 - x1 * y0
    return area / 2.0


def subsector_polygons(mapdata):
    vx = [v[0] for v in mapdata.vertexes]
    vy = [v[1] for v in mapdata.vertexes]
    margin = 64
    box = [(min(vx) - margin, min(vy) - margin), (min(vx) - margin, max(vy) + margin),
           (max(vx) + margin, max(vy) + margin), (max(vx) + margin, min(vy) - margin)]
    polys = [[] for _ in mapdata.ssectors]

    stack = [(len(mapdata.nodes) - 1, box)]
    while stack:
        node_id, poly = stack.pop()
        if node_id & 0x8000:
            ss = node_id & 0x7FFF
            count, first = mapdata.ssectors[ss]
            for k in range(count):
                v1, v2 = mapdata.segs[first + k][0], mapdata.segs[first + k][1]
                x1, y1 = mapdata.vertexes[v1]
                x2, y2 = mapdata.vertexes[v2]
                poly = clip_halfplane(poly, x1, y1, x2 - x1, y2 - y1, keep_right=True)
            polys[ss] = clean_poly(poly)
            continue
        x, y, dx, dy = mapdata.nodes[node_id][:4]
        right_child, left_child = mapdata.nodes[node_id][12], mapdata.nodes[node_id][13]
        stack.append((right_child, clip_halfplane(poly, x, y, dx, dy, keep_right=True)))
        stack.append((left_child, clip_halfplane(poly, x, y, dx, dy, keep_right=False)))
    return polys


def quantize(p, unit):
    return (round(p[0] * unit) / unit, round(p[1] * unit) / unit)


def finish_polygons(polys, unit=4):
    """Snap to the storage grid, cut edges at the 64-unit grid and remove T-junctions.

    Grid crossings of every edge are added to the shared point set first, so neighbouring polygons
    receive identical vertices on their common edges. Returns lists of (x, y) in map units
    (multiples of 1/unit).
    """
    snapped = [[quantize(p, unit) for p in poly] for poly in polys]
    points = set()
    for poly in snapped:
        points.update(poly)
        n = len(poly)
        for i in range(n):
            a, b = poly[i], poly[(i + 1) % n]
            for axis in (0, 1):
                lo, hi = sorted((a[axis], b[axis]))
                g = math.floor(lo / GRID) + 1
                while g * GRID < hi:
                    gv = g * GRID
                    t = (gv - a[axis]) / (b[axis] - a[axis])
                    other = round((a[1 - axis] + (b[1 - axis] - a[1 - axis]) * t) * unit) / unit
                    points.add((gv, other) if axis == 0 else (other, gv))
                    g += 1
    cell = 128.0
    buckets = {}
    for p in points:
        buckets.setdefault((math.floor(p[0] / cell), math.floor(p[1] / cell)), []).append(p)

    def candidates(minx, maxx, miny, maxy):
        for cx in range(math.floor(minx / cell), math.floor(maxx / cell) + 1):
            for cy in range(math.floor(miny / cell), math.floor(maxy / cell) + 1):
                yield from buckets.get((cx, cy), ())

    result = []
    for poly in snapped:
        n = len(poly)
        if n < 3 or abs(poly_area(poly)) < 0.25:
            result.append([])
            continue
        out = []
        for i in range(n):
            a, b = poly[i], poly[(i + 1) % n]
            out.append(a)
            ex, ey = b[0] - a[0], b[1] - a[1]
            length2 = ex * ex + ey * ey
            if length2 < 1e-9:
                continue
            inserts = []
            minx, maxx = min(a[0], b[0]) - 0.3, max(a[0], b[0]) + 0.3
            miny, maxy = min(a[1], b[1]) - 0.3, max(a[1], b[1]) + 0.3
            for p in candidates(minx, maxx, miny, maxy):
                if not (minx <= p[0] <= maxx and miny <= p[1] <= maxy):
                    continue
                t = ((p[0] - a[0]) * ex + (p[1] - a[1]) * ey) / length2
                if t <= 1e-4 or t >= 1 - 1e-4:
                    continue
                dist = abs((p[0] - a[0]) * ey - (p[1] - a[1]) * ex) / math.sqrt(length2)
                if dist < 0.2:
                    inserts.append((t, p))
            inserts.sort()
            for _, p in inserts:
                if p != out[-1] and p != b:
                    out.append(p)
        dedup = []
        for p in out:
            if not dedup or dedup[-1] != p:
                dedup.append(p)
        while len(dedup) > 1 and dedup[0] == dedup[-1]:
            dedup.pop()
        result.append(dedup if len(dedup) >= 3 else [])
    return result


def seg_lengths(mapdata):
    out = []
    for (v1, v2, angle, linedef, side, offset) in mapdata.segs:
        x1, y1 = mapdata.vertexes[v1]
        x2, y2 = mapdata.vertexes[v2]
        out.append(int(round(math.hypot(x2 - x1, y2 - y1))))
    return out
