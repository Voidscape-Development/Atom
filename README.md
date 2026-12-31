# Atom

Atom is an OBS Studio plugin for **atoms** — particles — and what you can do with them on stream.
It adds an **Atom Emitter** source plus an **Atom Designer** window for building the look and the
motion of an effect, with a live preview and a preset browser.

> Status: early but broad. The simulation, renderer (including an optional bloom pass), designer
> window, preset library, audio-reactive modulation, scene collision and the trigger API are in
> place; see [Roadmap](#roadmap) for what is not.

## What it does

### Atom Emitter source

Add **Atom Emitter** to a scene and press *Open Atom Designer…*. The OBS property page is
deliberately just that button (plus *Clear Live Atoms*): the designer is the only place that can
show a gradient, a curve and a live preview at once, and one editor cannot disagree with itself.

| | |
|---|---|
| **Source size** | Width and height of the emitter surface. |
| **Emitting location** | Single spot, bounding box (even or clustered), source edges, source center, circle/ring/arc, line, or polygon/star. Every shape has its own options. |
| **Atom Design** | Color, bloom, size, trail and fade path per atom layer — see below. |
| **Atom Physics** | Gravity and gravity direction, initial speed, emit angle and spread, drag, turbulence, lifetime and lifetime falloff, spin, destination endpoint, and per-atom offsets. |

### Atom Filter

Add **Atom Filter** to any video source (a webcam, an image, a game capture) to run a full Atom
effect around it. It is the same emitter and the same designer, with three differences:

* **Fitted to the source.** The emitter is always the source's own size, following it live, so
  *source edges*, *bounding box*, *ring* and every other shape wrap the source itself.
* **Behind or in front.** Each kind of atom chooses *Draw: behind the source* or *in front of the
  source*, so smoke can rise from behind a webcam while sparks fly over it.
* **Margin.** The filter's property page has a margin that grows the output on every side, so
  atoms can travel out past the source's edges instead of being clipped to them.

Filters have no scene position of their own, so scene collision and "a source in the scene"
destinations are not available on them.

### Atom Physics

* **Gravity** — positive falls, negative rises like embers or smoke.
* **Gravity direction** — any angle, so "gravity" can pull sideways.
* **Lifetime + falloff** — how long an atom lives, and the curve its age follows (linear, ease in,
  ease out, smooth, exponential, or a curve you draw).
* **Destination endpoint** — nothing, a fixed point, or another source in the scene. Atoms can be
  attracted, made to arrive exactly as their life runs out, or put into orbit; they can be removed
  on arrival, and each atom can aim at a slightly scattered target.
* **Extra forces** — optional wind, vortex, wander, bounds (bounce / wrap / remove), plus collision
  and attraction against other sources in the scene, each with their own parameters.

### Atom Design

The designer has three columns, and each answers one question:

* **Outline (left) — what is this effect made of?** Emitter, Atoms, Motion, Reacts to and Output.
  It is the only place anything is selected. Each kind of atom opens to show everything that
  belongs to it: shape and blending, size, glow, trail, color and fade over life, and variation.
  Tick boxes switch a kind of atom, a force or a link off without deleting it.
* **Preview (middle) — what does it look like?** The selection is drawn into it: the kind of atom
  being edited stays bright while the others dim, the emitter shape is marked out, and the launch
  direction and the destination can be aimed by dragging in the preview. Underneath, the **life
  tracks** put the selected atom's color, size and opacity on one birth-to-death axis.
* **Inspector (right) — what am I changing?** It always names the selection and says how far it
  reaches: one kind of atom, or the whole emitter.

*Presets and revert…* above the outline opens a pop-up with every preset, the effect as it is now
and the effect as it was when the designer was opened. Clicking one only shows it in the preview;
*Use this* applies it. Undo and redo cover everything, preset changes included.

Every numeric emitter-wide setting has a small wave button at the end of its row. It opens the
link that drives that setting from audio, an LFO or noise, creating one if there is none, and says
in the setting's own units how far it will move.

* **Color** — a single color, a lifetime gradient with as many stops as you like (drag to move,
  double-click to add or recolor, right-click to remove), or a random color picked per atom.
* **Bloom** — amount, radius and softness, from a tight light source to a diffuse puff of smoke.
* **Size** — base size, minimum size, and an editable size-over-life curve.
* **Trail** — streak, ribbon, comet or sparkle, with length, width, fade and segment count.
* **Fade path** — no fade, linear, ease out, hold, **flare** (firework-style ignite → travel →
  burnout), blink, pulse, or a curve you draw. Plus fade-in and flicker.
* **Atom shape** — soft circle, hard circle, ring, spark, star, square, procedural smoke, or your
  own image.
* **Sprite sheets** — animate an atom from a grid of frames in an image, spread over its life,
  looping at a fixed rate, or one random frame per atom.
* **Variation** — how much one atom differs from the next: position, angle, speed, size, lifetime,
  rotation, hue, brightness, opacity and spawn phase. It is set per kind of atom, so sparks can
  scatter while the flames they rise from stay even. Zero everywhere means every atom of that kind
  emits identically.
* **Layers** — a design can hold several kinds of atom, each with its own spawn weight, so one
  emitter can produce e.g. flames *and* sparks.

### Reactivity and output

* **Bloom quality** — per-atom glow (cheap, per layer), a post-process pass that blurs the whole
  emitter so light bleeds between atoms, or both.
* **Audio reactivity** — point Atom at any audio source; it meters overall level, peak and three
  bands, then any number of **modulation routes** drive parameters from it.
* **Modulation** — routes can be driven by audio, an LFO or smooth noise, and can target *any*
  numeric emission, physics or render parameter (30 of them today), adding to it, scaling it or
  replacing it, with per-route smoothing.
* **Tracked sources** — name other sources (or track the whole scene) and the collision and
  attraction forces act on their live on-screen rectangles.
* **Triggers** — every emitter exposes a burst / reset / start-stop trigger through OBS hotkeys, its
  own proc handler (for scripts and other plugins) and the `atom` obs-websocket vendor:

  ```json
  { "requestType": "CallVendorRequest",
    "requestData": { "vendorName": "atom", "requestType": "burst",
                     "requestData": { "source": "My Emitter", "count": 200 } } }
  ```

  Requests: `burst`, `reset`, `set_emitting`, `status`. To address an Atom Filter, add
  `"filter": "<filter name>"` with `source` set to the source it is on.

### Presets

Thirteen built-in presets (Embers, Fire, Sparks, Firework Flare, Smoke Puff, Fog Drift, Magic Dust,
Rune Circle, Confetti, Bubbles, Snow, Rain, and the audio-reactive Beat Sparks) with thumbnails that
are simulated live rather than stored as images. Anything you build can be saved as your own preset; user presets are JSON files
under the plugin's config directory and can be shared by copying the file.

## Architecture

The plugin is deliberately split so that new capabilities are additive:

```
src/atom-core/   simulation, module registries, config model   (no OBS, no Qt)
src/obs/         source, properties, serialization, renderer   (OBS only)
src/ui/          designer window, editors, preview             (Qt, drawing through src/obs)
```

Two ideas do most of the work:

**Module registries.** Emitter shapes, forces, atom shapes, trail styles, fade paths, lifetime
falloffs, endpoint providers and modulators are all entries in a `Registry<Interface>`, each carrying a
`ModuleInfo` with a parameter schema. Registering one makes it appear in the
designer and in saved settings — no UI or serialization code to touch. See
`registerBuiltinModules()` in `src/atom-core/atom-modules.cpp` for the pattern.

**Field tables.** Config structs describe themselves once, in `src/atom-core/atom-config.cpp`, as a
list of `FieldBinding`s. The designer widgets, the settings serializer and the list of modulation
targets are all generated from those tables, so a new option is one binding plus one locale string
— and it is audio-reactive for free.

Because `atom-core` knows nothing about OBS, the designer's preview runs the *same* simulation as
the rendered source, and it draws each frame with the source's own `AtomRenderer`, read back into
the window — bloom included, what you see in the preview is what goes out.

An emitter only simulates while something is showing it (a filter: while its source is showing),
so effects parked in other scenes cost nothing; it picks up where it left off when shown again.

## Building

Standard [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) build. Qt and the
frontend API are required (both are on by default) because of the designer window.

| Platform | Tooling |
|---|---|
| Windows | Visual Studio 18 2026, CMake 3.30.5 |
| macOS | Xcode 26.5, CMake 3.30.5 |
| Ubuntu 26.04 | CMake 3.28.3, `ninja-build`, `pkg-config`, `build-essential` |

```sh
cmake --preset ubuntu-x86_64      # or windows-x64 / macos
cmake --build --preset ubuntu-x86_64
```

`atom-core` has no OBS or Qt dependency, so its tests are a project of their own that needs
neither installed. CI runs them on every build:

```sh
cmake -S tests -B build-tests -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined"
cmake --build build-tests --target atom-core-tests && ./build-tests/atom-core-tests
```

The same project builds `atom-core-bench`, which prints the per-frame cost of the simulation, the
design evaluator and modulation for a stress emitter and every built-in preset, plus a checksum of
what was simulated. Run it in a release configuration before and after touching a hot path: the
timings show what the change bought, and an unchanged checksum shows the atoms still do the same
thing.

```sh
cmake -S tests -B build-bench -DCMAKE_BUILD_TYPE=Release
cmake --build build-bench --target atom-core-bench && ./build-bench/atom-core-bench
```

The build scripts in `.github/scripts` and the workflows in `.github/workflows` come from the
template and build the plugin on all three platforms.

## Roadmap

Known gaps:

* Trails are drawn as stretched sprite quads rather than a proper ribbon mesh.
* Collision treats every tracked source as its bounding rectangle; there is no per-pixel or
  per-shape collision.
* The designer preview runs LFO and noise modulation but not audio: it does not tap the audio graph.
* Modulation targets emission, physics and render parameters; per-layer design values are reachable
  only through the global size, bloom and opacity trims.
* An emitter used in several scenes at once tracks sources in one of them: the one on screen, or
  the first if several are. Scenes nested inside other scenes are not followed.
* Sub-frame emission is not interpolated, so very high rates at low frame rates emit in visible
  clumps.
* Only `en-US` translations so far.

## License

GPL-2.0-or-later, matching OBS Studio. See [LICENSE](LICENSE).
