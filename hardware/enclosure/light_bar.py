"""Phasmida light bar: low black housing that sits on top of a terrarium lid.

Cable end (electronics bay, an open compartment, nothing press-fit):
  * AtomS3 Lite on the Atomic PortABC base (A130, 64 x 24 x 29 mm) - laid on
    its side so it is 24 mm tall
  * M5Stack I2C hub, up to the 1-to-6 unit (48 x 24 x 10.8 mm); the 1-to-3
    hub (32 x 24) fits in the same spot
  * Unit TypeC2Grove (U151, 32 x 24 x 8 mm)
Light section:
  * two SK6812 strips (A035, 10 mm wide) along the side walls, 2 x 10 cm or
    2 x 20 cm, chained with a short Grove cable at the far end

Openings:
  * end wall: one wide slot for both USB-C cables (Atom + U151), with room
    to plug them in inside the bay
  * bay side walls: a slot on each side for the sensor Grove cables (ENV III probe,
    light, soil) that then go down through the lid into the terrarium

Modules and strips are taped (thin double-sided foam tape) to the inside of
the roof; the LEDs shine down through a slide-in diffuser.

Parts (print-ready STLs, flat side on the bed):
  body      - black PETG, printed roof-down, no supports
  bay_plate - black PETG, floor under the electronics
  diffuser  - transparent/natural PETG, floor under the LEDs (prints frosted)
  cap       - black PETG, clicks into the open end (no glue) and locks both plates

Usage:  python light_bar.py [out_dir]     (needs: pip install manifold3d numpy)
All sizes in mm.
"""

from __future__ import annotations

import os
import struct
import sys

import numpy as np
from manifold3d import CrossSection, JoinType, Manifold

# --------------------------------------------------------------------------
# Parameters
# --------------------------------------------------------------------------
CLR = 0.3            # fit clearance per side

WALL = 2.4           # side / end wall (sturdy enough for repeated assembly)
ROOF = 2.0           # roof thickness (carries the module clips)
LIP = 1.0            # ledge under the floor plates (keeps them from falling out)
PLATE_T = 1.5        # diffuser / bay plate thickness
GROOVE = 1.0         # groove depth into each side wall
CORNER_R = 4.0       # outer vertical corner radius

# Roof to floor plate. Tallest items: PortABC on its side (24) and the hubs
# with a Grove plug standing in a top socket (10.8 + plug + bend ~ 23).
INNER_H = 26.0

BAR_W = 70.0         # outer width (inside 65.2: PortABC 29 + hub 24 + snap clips)

# Snap clips that hold the modules against the roof (no tape). Each clip is a
# flexible arm hanging from the roof with a small chamfered lip at its end that
# hooks under the module.  (x0, length, y0, width, thickness): module boxes,
# x from the end wall, y from the inner face of the y = 0 wall.
CLIP_T, CLIP_W, CLIP_LIP, CLIP_GAP = 1.8, 10.0, 0.6, 1.2
MODULES = {
    # PortABC + AtomS3 Lite laid on its side; Atom end toward the end wall with
    # the same USB plug room as the U151,
    # Grove ports toward the strips. Clips grip the box part, away from the Atom.
    "portabc": dict(x0=22.0, l=64.0, y0=CLIP_GAP + CLIP_T, w=29.0, t=24.0, clips=(34.0, 50.0)),
    # TypeC2Grove, back on the roof, USB-C toward the end wall
    "u151": dict(x0=22.0, l=32.0, w=24.0, t=8.0, clips=(12.0,), far=True),
    # I2C hub 1-to-6 (48 long); the 1-to-3 (32 long) uses the same clips
    "hub": dict(x0=62.0, l=48.0, w=24.0, t=8.0, clips=(4.0, 18.0), far=True),
}

# Electronics bay length: U151 + hub in one row with plug room at both ends,
# PortABC + plug room in the other row.
USB_PLUG_ROOM = 22.0  # USB-C plug overmold + cable bend before the end wall
BAY_LEN = USB_PLUG_ROOM + 32.0 + 8.0 + 48.0 + 6.0     # = 116

STRIP_W = 10.0       # A035 board width
STRIP_EDGE = 6.0     # strip to side wall (room for a guide rib on both sides)
STRIP_GAP = 4.0      # bay to strip start (strip input plug)

# End-wall slot for the two USB-C cables (starts just above the floor plate)
USB_SLOT_W = 54.0     # both modules hang from the roof, so the slot runs
USB_SLOT_TOP = 1.5    # from the floor plate up to 1.5 mm under the roof
# Sensor-cable slot in a side wall of the bay, sitting on the floor plate
# (wide enough for a few Grove plugs to pass through)
SENSOR_SLOT_L, SENSOR_SLOT_H = 22.0, 12.0
SENSOR_SLOT_X = 0.895  # centre along the bay (0 = end wall, 1 = bay end); clear of the clips
SENSOR_SLOT_SIDES = (+1, -1)  # +1: hub side (y = W), -1: PortABC side (y = 0)

CAP_T = 2.0          # end cap plate
CAP_TONGUE = 6.0     # how deep the cap plugs into the body
SNAP_DEPTH = 0.5     # how far the cap's click wedges reach into the side walls
SNAP_LEN_Z = 8.0     # wedge length along the wall height

# Derived heights (z = 0 is the bottom of the lip, resting on the lid)
Z_GROOVE0 = LIP
Z_GROOVE1 = LIP + PLATE_T + CLR
Z_ROOF_IN = Z_GROOVE1 + INNER_H
H = Z_ROOF_IN + ROOF

VARIANTS = {
    # name: (strip length, slack at the far end for the U-turn cable)
    "2x10cm": (100.0, 15.0),
    "2x20cm": (200.0, 15.0),
}


def box(x0, y0, z0, x1, y1, z1) -> Manifold:
    return Manifold.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, y0, z0])


def rounded_plate(length, width, height, r) -> Manifold:
    cs = CrossSection.square([length - 2 * r, width - 2 * r]).translate([r, r])
    cs = cs.offset(r, JoinType.Round, circular_segments=48)
    return Manifold.extrude(cs, height)


def layout(strip_len, slack_far, W=BAR_W):
    bay = (WALL, WALL + BAY_LEN)
    sx0 = bay[1] + STRIP_GAP
    sx1 = sx0 + strip_len
    y_in0, y_in1 = WALL, W - WALL
    strips = [(sx0, sx1, y_in0 + STRIP_EDGE, y_in0 + STRIP_EDGE + STRIP_W),
              (sx0, sx1, y_in1 - STRIP_EDGE - STRIP_W, y_in1 - STRIP_EDGE)]
    inner_end = sx1 + slack_far
    return bay, strips, inner_end


def build(strip_len, slack_far):
    W = BAR_W
    bay, strips, inner_end = layout(strip_len, slack_far, W)
    body_len = inner_end                 # body is open at x = inner_end
    total_len = body_len + CAP_T
    top = Z_ROOF_IN + 0.01

    outer = rounded_plate(total_len, W, H, CORNER_R)

    # ---- body ----------------------------------------------------------
    body = outer - box(body_len, -1, -1, total_len + 1, W + 1, H + 1)
    body -= box(WALL, WALL, -1, body_len + 1, W - WALL, Z_ROOF_IN)          # cavity
    body -= box(WALL, WALL - GROOVE, Z_GROOVE0, body_len + 1, W - WALL + GROOVE, Z_GROOVE1)

    # USB-C cable slot in the end wall, sitting on top of the bay plate
    body -= box(-1, W / 2 - USB_SLOT_W / 2, Z_GROOVE1,
                WALL + 1, W / 2 + USB_SLOT_W / 2, Z_ROOF_IN - USB_SLOT_TOP)

    # sensor-cable slot in the side wall of the bay
    sx = bay[0] + BAY_LEN * SENSOR_SLOT_X
    for side in SENSOR_SLOT_SIDES:
        y0, y1 = (-1, WALL + GROOVE + 0.5) if side < 0 else (W - WALL - GROOVE - 0.5, W + 1)
        body -= box(sx - SENSOR_SLOT_L / 2, y0, Z_GROOVE1,
                    sx + SENSOR_SLOT_L / 2, y1, Z_GROOVE1 + SENSOR_SLOT_H)

    # strip guide ribs (1.5 mm tall) on the inner side of each strip
    gh, gt = 1.5, 1.0
    for (sx0, sx1, sy0, sy1) in strips:
        for y in (sy0 - CLR - gt, sy1 + CLR):
            if y < WALL + 0.5 or y + gt > W - WALL - 0.5:
                continue
            body += box(sx0, y, Z_ROOF_IN - gh, sx1, y + gt, top)

    # snap clips for the modules
    modules = {}
    y_in1 = W - 2 * WALL                       # inner width
    for name, m in MODULES.items():
        w = m["w"] + 2 * CLR
        y0 = (y_in1 - CLIP_GAP - CLIP_T - w) if m.get("far") else m["y0"]
        x0 = WALL + m["x0"]
        ya, yb = WALL + y0, WALL + y0 + w       # module faces (absolute y)
        z_lip = Z_ROOF_IN - m["t"] - 0.1        # catch face of the lip
        modules[name] = (x0, x0 + m["l"], ya, yb, m["t"])
        for cx in m["clips"]:
            xa, xb = x0 + cx, x0 + cx + CLIP_W
            for side in (-1, +1):
                if side < 0:
                    arm = box(xa, ya - CLIP_T, z_lip - 1.2, xb, ya, top)
                    def s(z, d):
                        return box(xa, ya - 0.01, z, xb, ya + d, z + 0.01)
                else:
                    arm = box(xa, yb, z_lip - 1.2, xb, yb + CLIP_T, top)
                    def s(z, d):
                        return box(xa, yb - d, z, xb, yb + 0.01, z + 0.01)
                lip = Manifold.batch_hull([s(z_lip - 1.2, 0.0), s(z_lip - 0.45, CLIP_LIP),
                                           s(z_lip - 0.01, CLIP_LIP)])
                body += arm + lip


    # ---- floor plates ------------------------------------------------------
    plate_w = W - 2 * WALL + 2 * GROOVE - 2 * CLR
    bay_len = bay[1] + 0.6 - WALL              # bay plate / diffuser joint
    bay_plate = box(0, 0, 0, bay_len, plate_w, PLATE_T)
    d_len = body_len - WALL - bay_len - CLR
    diffuser = box(0, 0, 0, d_len, plate_w, PLATE_T)

    # ---- cap: outer plate + tongue that holds the plates down --------------
    cap = outer - box(-1, -1, -1, body_len, W + 1, H + 1)
    # pry notch: a flat screwdriver slides in here to pop the cap out
    cap -= box(body_len - 1, W / 2 - 6, -1, total_len + 1, W / 2 + 6, LIP)
    cap += box(body_len - CAP_TONGUE, WALL + CLR, Z_GROOVE1 + CLR,
               body_len + 0.01, W - WALL - CLR, Z_ROOF_IN - CLR)
    cap -= box(body_len - CAP_TONGUE - 1, WALL + CLR + 1.6, Z_GROOVE1 + CLR + 1.6,
               body_len - 0.01, W - WALL - CLR - 1.6, Z_ROOF_IN - CLR - 1.6)

    # click: a wedge on each side of the tongue snaps into a pocket in the
    # inside of the side wall. Long ramp in, steeper face out, so it pushes in
    # easily and holds without glue, but can still be pulled out by hand.
    x0 = body_len - CAP_TONGUE                 # deep end of the tongue
    zc = (Z_GROOVE1 + Z_ROOF_IN) / 2
    hz = SNAP_LEN_Z / 2
    reach = CLR + SNAP_DEPTH                   # beyond the tongue face
    for side in (-1, +1):
        face = WALL + CLR if side < 0 else W - WALL - CLR
        def sl(x, d):
            y0, y1 = (face - d, face + 0.6) if side < 0 else (face - 0.6, face + d)
            return box(x, y0, zc - hz, x + 0.01, y1, zc + hz)
        wedge = Manifold.batch_hull([sl(x0 + 0.4, 0.0), sl(x0 + 3.4, reach), sl(x0 + 4.4, 0.0)])
        cap += wedge
        # pocket follows the wedge: 0.1 mm free at the ramp and tip, but its
        # back face sits 0.05 mm short of the wedge's back face, so the
        # click pulls the cap plate tight against the body (no axial play)
        wall_in = WALL if side < 0 else W - WALL
        def ps(x, d):
            y0, y1 = (wall_in - d, wall_in + 0.3) if side < 0 else (wall_in - 0.3, wall_in + d)
            return box(x, y0, zc - hz - 0.15, x + 0.01, y1, zc + hz + 0.15)
        body -= Manifold.batch_hull([ps(x0 + 0.2, 0.02), ps(x0 + 3.33, SNAP_DEPTH + 0.1),
                                     ps(x0 + 3.97, 0.02)])

    # crush ribs: thin ribs on the tongue that are 0.08 mm bigger than the
    # opening, so the cap sits without any rattle; tapered at the lead-in.
    # The bottom ribs also press the floor plates down into their grooves.
    rib_w, interf = 1.0, 0.08
    def rib(axis_pt0, axis_pt1):
        return Manifold.batch_hull([axis_pt0, axis_pt1])
    for side in (-1, +1):
        face = WALL + CLR if side < 0 else W - WALL - CLR
        out = CLR + interf
        for zr in (zc - hz - 3.0, zc + hz + 3.0):
            def s(x, d):
                y0, y1 = (face - d, face + 0.5) if side < 0 else (face - 0.5, face + d)
                return box(x, y0, zr - rib_w / 2, x + 0.01, y1, zr + rib_w / 2)
            cap += Manifold.batch_hull([s(x0, 0.0), s(x0 + 1.5, out), s(body_len - 0.01, out)])
    plate_top = Z_GROOVE0 + PLATE_T
    for yr in (W * 0.3, W * 0.7):
        def t(x, d):                                    # toward the roof
            return box(x, yr - rib_w / 2, Z_ROOF_IN - CLR - 0.5, x + 0.01, yr + rib_w / 2, Z_ROOF_IN - CLR + d)
        cap += Manifold.batch_hull([t(x0, 0.0), t(x0 + 1.5, CLR + interf), t(body_len - 0.01, CLR + interf)])
        def b(x, z_low):                                # down onto the floor plate
            return box(x, yr - rib_w / 2, z_low, x + 0.01, yr + rib_w / 2, Z_GROOVE1 + CLR + 0.5)
        cap += Manifold.batch_hull([b(x0, Z_GROOVE1 + CLR), b(x0 + 2.0, plate_top - 0.05),
                                    b(body_len - 0.01, plate_top - 0.05)])

    # ---- print orientation -------------------------------------------------
    body_p = body.mirror([0, 0, 1]).translate([0, 0, H])          # roof on bed
    cap_p = cap.rotate([0, 90, 0])                                 # plate on bed
    bb = cap_p.bounding_box()
    cap_p = cap_p.translate([-bb[0], -bb[1], -bb[2]])

    # assembled positions of the plates (for previews)
    y_pl = WALL - GROOVE + CLR
    placed = dict(
        bay_plate=bay_plate.translate([WALL, y_pl, Z_GROOVE0]),
        diffuser=diffuser.translate([WALL + bay_len, y_pl, Z_GROOVE0]),
    )
    info = dict(length=total_len, width=W, height=H, body_len=body_len,
                bay=bay, strips=strips, placed=placed, modules=modules)
    parts = dict(body=body_p, cap=cap_p, bay_plate=bay_plate, diffuser=diffuser)
    return body, cap, parts, info


def write_stl(m: Manifold, path: str):
    mesh = m.to_mesh()
    v = np.asarray(mesh.vert_properties)[:, :3].astype(np.float32)
    t = np.asarray(mesh.tri_verts).astype(np.int64)
    with open(path, "wb") as f:
        f.write(b"phasmida light bar".ljust(80, b" "))
        f.write(struct.pack("<I", len(t)))
        a, b, c = v[t[:, 0]], v[t[:, 1]], v[t[:, 2]]
        n = np.cross(b - a, c - a)
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
        rec = np.zeros(len(t), dtype=[("n", "<f4", 3), ("a", "<f4", 3), ("b", "<f4", 3),
                                       ("c", "<f4", 3), ("attr", "<u2")])
        rec["n"], rec["a"], rec["b"], rec["c"] = n, a, b, c
        f.write(rec.tobytes())


PLUG_CLR = 0.15      # plug-in-slot clearance per side (snug)
PLUG_FLANGE = 3.0    # flange overlap around the slot (left, right, top)
PLUG_FLANGE_T = 1.5
PLUG_SNAP = 0.4      # snap lip that hooks behind the inner wall face (top edge)
CABLE_NOTCH_W, CABLE_NOTCH_H = 16.0, 4.0   # passes ~3 Grove cables


def build_slot_plug(cable: bool) -> Manifold:
    """Plug for a side sensor slot, printed flange-down.

    Local axes: x along the slot, y up the wall (y = 0 is the slot bottom,
    which sits on the floor plate), z out of the wall (z = 0 outer face).
    The flange covers 3 mm around the slot and 2 mm below it (the wall goes
    on below the slot). The cable version has a notch along the bottom so
    up to three Grove cables pass under it while the rest stays closed.
    """
    L, Hs = SENSOR_SLOT_L, SENSOR_SLOT_H
    below = min(2.0, Z_GROOVE1 - 0.3)
    flange = rounded_plate(L + 2 * PLUG_FLANGE, Hs + PLUG_FLANGE + below, PLUG_FLANGE_T, 2.0)
    flange = flange.translate([-PLUG_FLANGE, -below, -PLUG_FLANGE_T])
    insert_d = WALL                                    # through the wall
    insert = box(PLUG_CLR, 0.0, 0.0, L - PLUG_CLR, Hs - PLUG_CLR, insert_d)
    # hollow the insert into a frame so it can flex a little when snapping
    insert -= box(PLUG_CLR + 1.6, 1.6, 0.0 - 0.01, L - PLUG_CLR - 1.6, Hs - PLUG_CLR - 1.6, insert_d + 1)
    snap = box(PLUG_CLR + 4, Hs - PLUG_CLR - 0.01, insert_d,
               L - PLUG_CLR - 4, Hs - PLUG_CLR + PLUG_SNAP, insert_d + 0.8)
    # back-fill a tab under the snap so it is attached to the frame
    tab = box(PLUG_CLR + 4, Hs - PLUG_CLR - 1.6, insert_d, L - PLUG_CLR - 4, Hs - PLUG_CLR, insert_d + 0.8)
    plug = flange + insert + snap + tab
    # pry notch in the top edge of the flange (fingernail / small screwdriver)
    plug -= box(L / 2 - 4, Hs + PLUG_FLANGE - 1.0, -PLUG_FLANGE_T - 1, L / 2 + 4, Hs + PLUG_FLANGE + 1, 0.0 - 0.6)
    if cable:
        plug -= box(L / 2 - CABLE_NOTCH_W / 2, -below - 1, -PLUG_FLANGE_T - 1,
                    L / 2 + CABLE_NOTCH_W / 2, CABLE_NOTCH_H, insert_d + 2)
    # print orientation: flange on the bed
    return plug.translate([PLUG_FLANGE, below, PLUG_FLANGE_T])


def main(out_dir: str):
    os.makedirs(out_dir, exist_ok=True)
    for kind in ("blank", "cable"):
        m = build_slot_plug(kind == "cable")
        assert m.status().name == "NoError", (kind, m.status())
        write_stl(m, os.path.join(out_dir, f"light_bar_slot_plug_{kind}.stl"))
        bb = m.bounding_box()
        print(f"slot plug {kind}: {bb[3]-bb[0]:.1f} x {bb[4]-bb[1]:.1f} x {bb[5]-bb[2]:.1f} mm")
    for name, params in VARIANTS.items():
        body, cap, parts, info = build(*params)
        for part, m in parts.items():
            assert m.status().name == "NoError", (name, part, m.status())
            write_stl(m, os.path.join(out_dir, f"light_bar_{name}_{part}.stl"))
        print(f"{name}: {info['length']:.1f} x {info['width']:.1f} x {info['height']:.1f} mm; "
              + ", ".join(f"{k} {v.volume()/1000:.1f} cm3" for k, v in parts.items()))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else
         os.path.join(os.path.dirname(os.path.abspath(__file__)), "stl"))
