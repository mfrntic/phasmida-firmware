# Light bar housing (terrarium lid)

A low black bar that sits on top of the terrarium lid. Nothing is glued. Every part clicks or slides in, so the bar can be taken apart and put back together repeatedly.

The cable end holds the electronics bay. Each module snaps into its own pair of clips under the roof:
- AtomS3 Lite on the Atomic PortABC base, laid on its side;
- an I2C hub, the 1-to-6 unit or the smaller 1-to-3 (same clips);
- a TypeC2Grove (U151), with about 20 mm in front of its USB-C for the plug.

The rest of the bar holds two SK6812 strips, each 6 mm in from a side wall with a guide rib on both sides. The strips are about 40 mm apart, so the light comes from two lines. The strips are taped to the roof.

| Variant | Outer size (L × W × H) |
|---|---|
| `2x10cm` | 239 × 70 × 30.8 mm |
| `2x20cm` | 339 × 70 × 30.8 mm (needs a print bed of at least 340 mm) |

Walls are 2.4 mm thick and the roof is 2.0 mm thick.

**Openings**
- **End wall:** one 54 mm wide slot for both USB-C cables (Atom + U151). It runs from the floor plate to 1.5 mm under the roof, because the U151 plug sits high (about 25 mm) and the Atom plug low.
- **Both side walls of the bay:** a 22 × 12 mm slot on each side, just above the floor plate, at the strip end of the bay (clear of the module clips). One is on the hub side and one on the PortABC side.
  - The sensor Grove cables (ENV III probe, light, soil) leave through whichever slot is closer and go down through the lid into the terrarium.
  - Keep the sensors in the terrarium, not in the housing. The LEDs warm the housing.
  - `SENSOR_SLOT_SIDES` in `light_bar.py` picks the sides.
- **No wall between the bay and the strips.** The Grove lead runs straight along the roof from the U151 to the first strip. The black bay plate hides the electronics from below.

## Print files (`stl/`)

| Part | Material | Notes |
|---|---|---|
| `*_body.stl` | black PETG | roof down on the bed, no supports, 0.2 mm layers, 3–4 walls |
| `*_cap.stl` | black PETG | plate down, 0.16 mm layers; clicks into the body |
| `*_bay_plate.stl` | black PETG | 1.5 mm solid floor under the electronics |
| `*_diffuser.stl` | transparent / natural PETG | 1.5 mm floor under the LEDs, prints frosted, 100 % infill; or cut it from opal sheet (≤ 1.8 mm) |
| `light_bar_slot_plug_blank.stl` | black PETG | closes an unused side slot; flange down |
| `light_bar_slot_plug_cable.stl` | black PETG | closes a side slot but leaves a 16 × 4 mm notch for up to three Grove cables; flange down |

The slot plugs are the same for both variants. Each bar has two slots, so order a cable plug and a blank plug per bar. Use PETG, not PLA. PLA softens around 55 °C and degrades in the warm, humid terrarium air.

## How it holds together

| Part | Holds by | Comes out by |
|---|---|---|
| Modules | Clip arms (1.8 mm thick, 10 mm wide) hanging from the roof. A chamfered 0.6 mm lip snaps under the module. Each arm has 1.2 mm of room behind it to flex. | Pushing the two arms outward with a fingernail or small screwdriver, then lifting the module off |
| Cap | Two wedges on its tongue click into matching pockets in the side walls and pull the cap tight against the body. Thin crush ribs remove any rattle and press the floor plates into their grooves. | A flat screwdriver in the notch at the bottom edge of the cap, then levering it out |
| Slot plugs | A snap lip behind the wall | A small screwdriver in the notch at the top of the flange |
| Floor plates | Grooves, held down by the cap | Sliding them out once the cap is off |

## Assembly

1. Snap the modules into their clips. Place them as in `preview_*_sections.png`:
   - U151 back to the roof, USB-C toward the end wall;
   - the hub next to it, back to the roof;
   - PortABC + Atom on its side, Atom end toward the end wall, with 22 mm left in front of it for the USB-C plug, Grove ports toward the strips.
2. Wire it up:
   - Atom PORT.C → U151 input;
   - U151 output → first strip;
   - first strip output → second strip (short cable at the far end);
   - PORT.A → hub → sensor cables out through a side slot (PORT.B soil through the PortABC-side slot).
3. Tape the strips to the roof between the guide ribs.
4. Fit the slot plugs, the cable plug over the cables.
5. Slide the bay plate in from the open end and push it to the end wall. Slide in the diffuser and push the cap in until it clicks.

Take it apart in the reverse order.

FDM prints vary by about ±0.1 mm. If a clip or the cap is too tight, sand the lip or rib lightly. If it is too loose, adjust `CLIP_LIP` or `SNAP_DEPTH` and regenerate.

Set the firmware to match the strips:
- `rgbLedCount`: 30 for 2 × 10 cm (2 × 15), 58 for 2 × 20 cm.
- `rgbMaxCurrentA`: about 2.5 on a 3 A USB-C port.

## Regenerate

```
pip install manifold3d numpy
python light_bar.py
```

All sizes are parameters at the top of `light_bar.py`: walls, width, bay length, module boxes and clips, slots, snap depths.
