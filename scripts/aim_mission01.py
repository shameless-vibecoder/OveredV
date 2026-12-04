#!/usr/bin/env python3
"""Closed-loop Select Mission cursor aimer for ACV unattended tests.

Locates the 1-px orange-red crosshair intersection (rx, ry) and the bright white
Order Mission 01 card centroid (cx, cy) inside the Select Mission map viewport,
and prints a PAD_FILE stick command (or 'ON_CARD') to center the crosshair.
"""
import sys
from PIL import Image


def analyze(img_path):
    im = Image.open(img_path).convert("RGB")
    W, H = im.size
    data = im.tobytes()

    def is_red(x, y):
        i = (y * W + x) * 3
        r, g, b = data[i], data[i + 1], data[i + 2]
        return r > 110 and (r - g) > 45 and (r - b) > 60 and b < 100

    def is_cyan(x, y):
        i = (y * W + x) * 3
        r, g, b = data[i], data[i + 1], data[i + 2]
        return g > 120 and b > 120 and r < 115 and (g - r) > 35 and (b - r) > 35

    def span_around(center, limit, pred, max_gap=60):
        lo = center
        gap = 0
        for p in range(center - 1, -1, -1):
            if pred(p):
                lo = p
                gap = 0
            else:
                gap += 1
                if gap > max_gap:
                    break
        hi = center
        gap = 0
        for p in range(center + 1, limit):
            if pred(p):
                hi = p
                gap = 0
            else:
                gap += 1
                if gap > max_gap:
                    break
        return lo, hi

    # Scan for the 1-px orange-red crosshair FIRST (step 1 on line axis, step 4 along line).
    # Checking red first prevents unrelated cyan windows/videos on other monitors from
    # falsely triggering ON_CARD while the map's red crosshair is still visible.
    row_red = [0] * H
    best_ry, best_rc = -1, 0
    for y in range(H):
        off = y * W * 3
        cnt = 0
        for x in range(0, W, 4):
            i = off + x * 3
            r, g, b = data[i], data[i + 1], data[i + 2]
            if r > 130 and (r - g) > 55 and (r - b) > 70 and b < 90:
                cnt += 1
        row_red[y] = cnt
        if cnt > best_rc:
            best_rc, best_ry = cnt, y

    col_red = [0] * W
    best_rx, best_cc = -1, 0
    for x in range(W):
        cnt = 0
        for y in range(0, H, 4):
            i = (y * W + x) * 3
            r, g, b = data[i], data[i + 1], data[i + 2]
            if r > 130 and (r - g) > 55 and (r - b) > 70 and b < 90:
                cnt += 1
        col_red[x] = cnt
        if cnt > best_cc:
            best_cc, best_rx = cnt, x

    if best_rc >= 150 and best_cc >= 80:
        x_min, x_max = span_around(best_rx, W, lambda x: is_red(x, best_ry))
        y_min, y_max = span_around(best_ry, H, lambda y: is_red(best_rx, y))
        if (x_max - x_min) >= 700 and (y_max - y_min) >= 350:
            pass
        else:
            best_rc = 0
    else:
        best_rc = 0

    if best_rc == 0:
        # No red crosshair: check for the thin 1-px cyan locked-on crosshair (card already
        # highlighted, e.g. "Play Order Mission 01. Difficulty: 1"). Reject broad solid cyan
        # regions on other monitors by requiring thin-line contrast (+-4 px off-axis drop)
        # and a viewport-sized span (700..1320 wide, 350..760 tall).
        row_c = [0] * H
        for y in range(H):
            off = y * W * 3
            cnt = 0
            for x in range(0, W, 4):
                i = off + x * 3
                r, g, b = data[i], data[i + 1], data[i + 2]
                if g > 120 and b > 120 and r < 115 and (g - r) > 35 and (b - r) > 35:
                    cnt += 1
            row_c[y] = cnt
        col_c = [0] * W
        for x in range(W):
            cnt = 0
            for y in range(0, H, 4):
                i = (y * W + x) * 3
                r, g, b = data[i], data[i + 1], data[i + 2]
                if g > 120 and b > 120 and r < 115 and (g - r) > 35 and (b - r) > 35:
                    cnt += 1
            col_c[x] = cnt

        best_cy, best_crc = -1, 0
        for y in range(4, H - 4):
            if row_c[y] > best_crc and row_c[y] >= 150:
                if row_c[y - 4] < row_c[y] * 0.6 and row_c[y + 4] < row_c[y] * 0.6:
                    best_crc, best_cy = row_c[y], y
        best_cx, best_ccc = -1, 0
        for x in range(4, W - 4):
            if col_c[x] > best_ccc and col_c[x] >= 80:
                if col_c[x - 4] < col_c[x] * 0.6 and col_c[x + 4] < col_c[x] * 0.6:
                    best_ccc, best_cx = col_c[x], x
        if best_cy >= 0 and best_cx >= 0:
            cx0, cx1 = span_around(best_cx, W, lambda x: is_cyan(x, best_cy))
            cy0, cy1 = span_around(best_cy, H, lambda y: is_cyan(best_cx, y))
            if 700 <= (cx1 - cx0) <= 1320 and 350 <= (cy1 - cy0) <= 760:
                return {"rx": best_cx, "ry": best_cy, "cx": best_cx, "cy": best_cy,
                        "wn": best_crc, "box": (cx0, cy0, cx1, cy1), "locked": True}
        return None

    # Find the bright white Order Mission 01 card inside the map viewport.
    # Now that the satellite terrain map renders, scattered white snow/coastal
    # speckles appear in the lower-right of the map and would pull a global
    # centroid off the card. Bin bright neutral pixels (R,G,B > 205) onto an
    # 8-px grid, find the densest 3x4 cell (24x32 px) solid card cluster, and
    # compute the exact centroid inside +-24 px of that peak.
    cell = 8
    gw = max(1, (x_max - x_min) // cell + 1)
    gh = max(1, (y_max - y_min) // cell + 1)
    grid = [0] * (gw * gh)
    for y in range(y_min + 10, y_max - 10, 2):
        off = y * W * 3
        gy = (y - y_min) // cell
        row_off = gy * gw
        for x in range(x_min + 10, x_max - 10, 2):
            i = off + x * 3
            r, g, b = data[i], data[i + 1], data[i + 2]
            if r > 205 and g > 205 and b > 205 and abs(r - b) < 35 and abs(r - g) < 35:
                gx = (x - x_min) // cell
                grid[row_off + gx] += 1

    best_score, best_gx, best_gy = 0, -1, -1
    for gy in range(max(0, gh - 3)):
        for gx in range(max(0, gw - 2)):
            s = 0
            for dy in range(4):
                ro = (gy + dy) * gw + gx
                s += grid[ro] + grid[ro + 1] + grid[ro + 2]
            if s > best_score:
                best_score, best_gx, best_gy = s, gx, gy

    if best_score < 20:
        return {"rx": best_rx, "ry": best_ry, "cx": None, "cy": None, "wn": best_score,
                "box": (x_min, y_min, x_max, y_max)}

    px0 = max(x_min + 4, x_min + best_gx * cell - 8)
    px1 = min(x_max - 4, x_min + (best_gx + 3) * cell + 8)
    py0 = max(y_min + 4, y_min + best_gy * cell - 8)
    py1 = min(y_max - 4, y_min + (best_gy + 4) * cell + 8)

    wx_sum = wy_sum = wn = 0
    for y in range(py0, py1, 2):
        off = y * W * 3
        for x in range(px0, px1, 2):
            i = off + x * 3
            r, g, b = data[i], data[i + 1], data[i + 2]
            if r > 185 and g > 185 and b > 185 and abs(r - b) < 40 and abs(r - g) < 40:
                wx_sum += x
                wy_sum += y
                wn += 1

    if wn < 15:
        return {"rx": best_rx, "ry": best_ry, "cx": None, "cy": None, "wn": wn,
                "box": (x_min, y_min, x_max, y_max)}

    return {"rx": best_rx, "ry": best_ry, "cx": wx_sum / wn, "cy": wy_sum / wn,
            "wn": wn, "box": (x_min, y_min, x_max, y_max)}


def main():
    if len(sys.argv) < 2:
        print("usage: aim_mission01.py <screenshot.png> [px_per_frame]", file=sys.stderr)
        sys.exit(2)
    info = analyze(sys.argv[1])
    if not info:
        print("NO_MAP")
        sys.exit(1)
    if info["cx"] is None:
        print(f"NO_CARD rx={info['rx']} ry={info['ry']} box={info['box']}")
        sys.exit(1)

    dx = info["cx"] - info["rx"]
    dy = info["cy"] - info["ry"]
    # Calibrated against Select Mission map (60 fps): ~6.0 px/frame at full stick.
    px_per_frame = float(sys.argv[2]) if len(sys.argv) > 2 else 6.0
    print(f"# rx={info['rx']:.1f} ry={info['ry']:.1f} cx={info['cx']:.1f} cy={info['cy']:.1f} dx={dx:.1f} dy={dy:.1f} wn={info['wn']} box={info['box']}", file=sys.stderr)

    if abs(dx) <= 9.0 and abs(dy) <= 12.0:
        print("ON_CARD")
        return

    dist = max(abs(dx), abs(dy))
    frames = max(1, min(35, int(round(dist / px_per_frame))))
    lx = max(0, min(255, int(round(128 + 127 * (dx / dist)))))
    ly = max(0, min(255, int(round(128 + 127 * (dy / dist)))))
    print(f"0x0 {frames} {lx} {ly}")


if __name__ == "__main__":
    main()
