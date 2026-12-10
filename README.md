# aut0tun3

Live vocal pitch correction (autotune) for the **External Audio** track on the OP–XY.

Confirmed working with **Open-XY 0.0.8** on OP–XY OS 1.2.1.

It's an unofficial community project, not made or supported by teenage engineering. Custom firmware is at your own risk; keep a copy of your stock `os.ldr`.

## Signal chain

Low cut → Noise gate → Pitch correction + octave → Compressor → Drive → Out level

## Features

- Snaps to the **Brain's key and scale** by default, or a chromatic, major or minor scale you pick
- 13 modes, from hard snap to natural, plus character modes (808S is the default)
- Octave shift of −1 or +1
- **Note Hold** as a time, or synced to the sequencer grid (1/32 to 1/4) while it plays
- Noise gate, simple compressor (Comp, Ratio, Speed, Makeup) and low cut, on by default
- Drive and an output level trim
- Mono input, Left or Right, sent to both sides
- Total bypass
- Keeps your input on line in or USB when you change projects, instead of switching to the internal mic

## Controls (External Audio track)

| Where | What |
|---|---|
| M1, tap **Shift** | Page 1: Root, Scale, Drive. Tap again for page 2: Octave, Out level, Mode. A third tap closes it. |
| M1, **click encoder 4** | Total bypass on/off |
| M1, **click encoder 3** | Low cut on/off |
| **Double-press M2** | Detail pages; press M2 to move through them. 1: Gate, Range, Hold, Release. 2: Gate atk, Gate key, Voice hold, Input. 3: Comp, Ratio, Speed, Makeup. 4: Note Hold, Strength. |

With Scale on **Brain**, Root shows "–": the Brain's key and scale decide the notes.

## Install

You need the Open-XY SDK set up as its [build guide](https://github.com/etcetc000/open-xy/blob/staging/docs/build.md) describes, including your own stock OP–XY 1.2.1 `os.ldr`.

1. Get Open-XY 0.0.8 at the commit this patch was made for, and apply the patch:

   ```bash
   git clone https://github.com/etcetc000/open-xy.git
   cd open-xy
   git checkout 1059d7ae
   git apply /path/to/aut0tun3/patches/live-input.patch
   python sdk.py toolchain fetch
   ```

2. Run the tests:

   ```bash
   python sdk.py test --extension /path/to/aut0tun3/extension
   ```

3. Add `{"path": "/path/to/aut0tun3/extension"}` under `"extensions"` in your build collection (`collection-example.json` has it on its own), then build and push as the build guide describes:

   ```bash
   python sdk.py build --collection /path/to/your-collection.json --stock-os /path/to/stock/os.ldr --out ../aut0tun3-build
   python sdk.py device push ../aut0tun3-build/candidate
   ```

## What's here

- `extension/`: the pitch correction itself, with its tests in `extension/tests/`.
- `patches/live-input.patch`: the changes it needs in the SDK's External Audio code (detail pages, bypass, low cut toggle, Shift pages, sequencer clock for Note Hold, the input source fix), with tests.
- `collection-example.json`: a build collection with only aut0tun3.

## Licence

MIT. See `LICENSE`.
