# byondapi-sim

A BYOND 516 test world whose simulations run in native C++ through **byondapi** (`call_ext`): particle liquids,
turf water, fire, steam, lighting, field of view, realistic blood and gore, dismemberment, and the rest. DM handles
the game rules, input and objects, while C++ handles the physics and decides what to write back to BYOND.

The guiding rules throughout:

- **Simulate in C++, write to BYOND only what changes.** Every byondapi var write is of a value quantised to what can
  be seen, and only when it changes.
- **Do no work nobody can see.** Drawing is culled to players' views, and liquids out of view are frozen.
- **Let the client play what it can.** Pre-baked looping animations and `animate()` chains replace per-tick
  server updates wherever nothing in the game reads the result.

---

## Building and running

Requirements:

- BYOND 516 for Linux (32-bit). By default it's expected at `~/byond-516/byond`; override with `make BYOND=...`.
- g++ with multilib (`-m32`).
- zlib, for the host-side icon generator.
- Python 3, only to rebuild the hand-made body sprites (`tools/build_body.py`).

```sh
make          # builds libsim.so (C++), the procedural icons (tools/icons.cpp) and sim.dmb
make run      # DreamDaemon sim.dmb 6000 -trusted -invisible
```

The server must run `-trusted`, because `call_ext` into a native library is refused in safe mode. Connect with
DreamSeeker to `byond://127.0.0.1:6000`.

### Media (not included)

Some media is third-party and is not redistributed. The game runs without it, and the features that use it go
silent or blank. To use your own:

| Path | Used by |
|---|---|
| `sounds/song.ogg` | the song the **Dance** verb plays (audio only; strip cover-art tracks with `ffmpeg -vn`) |
| `sounds/no.ogg` | the song the **NO** screen plays |
| `dances/*.json` | dance animations, converted from Garry's Mod animations by `tools/convert_dance.py` |
| `icons/ss13_wiki.png` | the NO screen's scrolling background (480 px wide, `NO_WIKI_HEIGHT` tall) |
| `icons/byond_logo.png` | the NO screen's bouncing logos (32×32) |
| `icons/nextbot.png` | the nextbot's picture (any size; scaled to 48 px). Without it, a generated placeholder face |

---

## Controls

| Input | Action |
|---|---|
| WASD / arrows | Walk (pixel movement, 60 ticks a second) |
| Left button (hold) | Flamethrower toward the mouse |
| Ctrl + left click | Blunt blow on someone in reach |
| Right click | Cut someone in reach, where the mouse is |
| Right drag (with a sword) | Slash along the drawn line (see Swords) |
| Middle click | Shoot a bullet toward the mouse |
| Shift + left click | Drill the first wall that way |
| Shift + right click / drag | Pour water or blood droplets, or place a turf-water source (not while holding a sword) |
| 1–5 | Limitless powers, aimed at the mouse (once picked up) |
| Right drag (with Shrine) | Dismantle along the drawn line, at any distance |
| 1, Shift+1, 2, Shift+2, 3 (hold) | Shrine: Dismantle, Dismantle Rush, Cleave, Cleave Rush, Divine Flame (hold up to 10 s) |
| Q | Switch between Limitless and Shrine, for someone with both |
| K | Sandevistan on or off (debug) |
| R | Ragdoll: fall down limp, or get back up (WASD crawls while down) |

Verbs (Commands tab): `Go-spawn`, `Go-field`, `Go-blood-room`, `Go-water-room`, `Go-wave-pool`, `Switch-liquid`, `Set-color`,
`Clear-water`, `Clear-blood`, `Toggle-collisions`, `Toggle-sticky`, `Extinguish`, `Simple-fire`, `Change-hair`,
`Dance`, `NO`, `Respawn`, `Respawn-dummy`, `Gib-dummy`, `Suicide` (die and lose your power ups), `Add`,
`Sandevistan`, `Spawn-nextbot`, `Remove-nextbots`, `Ragdoll`, `Ragdoll-stats`. The powers have
their own tabs, `Limitless` and `Sukuna`.

---

## Features

### Map and movement

- **Maze** (`maze.cpp`): a recursive-backtracker (DFS) maze over a 49×49 area with 3-tile cells, carved rooms for
  spawn, the blood room, the water room and the wave pool, and an outer wall.
- **Open field:** east of the maze, 32 tiles of grass (four generated variants) under blue moonlight, reached through
  three openings, making the world 81×49. The Limitless orb, Sukuna's Finger and three dummies are there.
- **Pixel movement** at 60 ticks a second. WASD is held through `client.script` key-down and key-up macros with
  instant verbs, and `glide_size` equals the step, so each step slides over exactly one tick.
- **Drill** (`dig.cpp`): walls are 4×4 grids of 8 px blocks. The drill finds the first solid block along the line to
  the mouse, up to 3 tiles, and breaks blocks within a radius. A wall tile turns into floor plus one dense 8×8 object
  per remaining block, with edge sprites from a 16-state mask. Liquids, light and sight see the holes.
- **Field of view** (`fov.cpp`): symmetric shadowcasting (Albert Ford's algorithm) at block resolution, drawn as
  per-player darkness images whose alpha is the share of each tile that is seen.

### Liquids

- **Particle water and blood** (`particles.cpp`): Clavet, Beaudoin and Poulin's double density relaxation (SCA 2005,
  following hongru/fluid's constants).
  - Neighbours are found through a uniform grid, with squared-distance checks before any square root.
  - Walls are boxes at block resolution, with a soft push and a hard clamp.
- **Wading:** a player is a moving collider. Water within reach gets an impulse of the form of Clavet's viscosity
  impulse, so walking pushes a bow wave and leaves a wake.
- **Sticky mode:** Clavet's stickiness term makes water cling to players and slow them down. Blood never clings, but
  slows anyone wading through it.
- **Reservoirs:** the blood and water rooms are kept full, topped up into their emptiest spots. A reservoir does not
  refill where fire is burning, so a room on fire boils down and refills afterwards.
- **Water surface:** a height field at 8 px, stepped with Hugo Elias's 2D ripple algorithm, only over the area of
  water that is awake. Moving players press it down, which leaves rings and a wake.
- **Depth shading:** a summed-area table of droplets per cell gives each droplet the depth of water around it, which
  sets its colour and alpha. A plane master draws one outline round the pond, using an outline filter and a colour
  matrix.
- **Wading players:** every water droplet also draws on a plane above the players' lower bodies and below their upper
  bodies. That plane is masked by the lower bodies' render target with an alpha filter, so water covers a leg exactly
  where droplets are, and more where the water is deeper.
- **Frozen when unwatched:** droplets outside every player's view stop being integrated, relaxed and drawn, while
  still acting as solid neighbours. Liquid nobody can see costs almost nothing.
- **Object pools:** droplets that boil away or are cleared go back to a pool and are reused for refills.
- **Turf water** (`pipes.cpp`): the virtual-pipes shallow-water model, with depth per tile and flows between tiles.
  Sources hold a finite volume and dry up.
- **Wave pool** (`waves.cpp`): one water image bent by BYOND's `wave` and `ripple` filters. C++ decides where, when,
  how strong and how fast each ripple is from players' motion, using the capillary-gravity dispersion relation.

### Fire

- **Flamethrower** (`fire.cpp`):
  - Particles leave the player as hot streaks, slow under drag and stop 2.5–5 tiles out.
  - They catch over their first second, burn, die down to embers and go out 10 s after firing.
  - The cone is ±4.4°.
- **Interaction:** flames push and pull through the same double density relaxation, so fire clumps into bigger fires.
- **Settling:** a flame that has landed and stopped skips motion and relaxation until something disturbs it.
- **Sprites** (`tools/icons.cpp`):
  - Flames are generated with the PSX Doom fire algorithm (Fabien Sanglard's write-up) and Doom's palette, warmed.
    There are 4 sizes × 3 variants, plus streak, ember and candle states.
  - Each state plays a pre-baked random walk through its frames: each next frame is 1, 2 or 3 ahead (70/20/10%),
    looping without a seam.
- **Patches:** crowded 20 px cells draw as one wide patch of tongues instead of one object per flame, with
  hysteresis on merging.
- **Light:** each burning tile gets an additive glow in the light map, with its flicker an `animate()` loop on the
  client.
- **Sparks and smoke:** pre-baked loops with random drift, variants, mirroring and sway, replacing BYOND particles.
  `Simple-fire` hides them for one player through `invisibility` and `see_invisible`, so they are never sent to that
  client.
- **Catching:** a moving flame that crosses someone else's body catches on it with 70% chance, rolled once per body.
  It rides that pixel as a candle-shaped flame that dies down over 4 s and chars the limb.
- **Ownership:** flames record who fired them. A player's own fire never catches on them or hurts them.
- **Heat map:** burning flames stamp their heat into an 8 px grid every 4 ticks. Boiling, burning and blood all read
  it with one lookup.
- **Wind:** an air blower (cone push, flame lean through a skew transform, dimming, blow-out after 3 s) is
  implemented but switched off.

### Steam and boiling

- **Boiling:** water and blood droplets in fire fill a boil meter (about 4 s at one flame's heat) and turn to vapour.
  While boiling they show bubbles from a reused ring of objects, and a simmering water droplet makes its stretch of
  the pond's outline wobble.
- **Steam:** a pre-generated looping steam column. Boiling adds to a steam level per 2×2-tile cell, which fades. A
  pooled object per steaming cell has its alpha, size and colour (the liquid's vapour colour) written only when the
  level crosses a step.

### Lighting

- **Light map** (`light.cpp`): lamps light tile corners, with a line-of-sight march through the 8 px wall blocks, so
  drilled holes let light through.
  - Each lit tile carries one object whose colour matrix blends its four corner colours bilinearly from a gradient
    icon, the corner technique SS13 lighting uses.
  - A multiply plane master and a full-screen ambient backdrop complete it, so unlit tiles need no object.
- **Cost:** lamps are recomputed only when the drill breaks a block within reach, and only tiles whose colour changed
  are written. With nothing changing, the step makes no byondapi call.

### Blood, wounds and gore

`blood.cpp` adapts the design of zblood ("Physics Blood for NPC Rework", a Garry's Mod addon) from a 3D mesh to a
32×32 front-facing sprite of separate limbs on a top-down floor.

- **Body grid:** each sprite pixel belongs to the limb drawn on top there. Its blood is drawn inside that limb, which
  uses `KEEP_TOGETHER`, so blood swings, dances and dents with the limb.
- **Transform-aware:** the mob's transform matrix is passed to C++. Gravity in sprite space is the inverse of the
  matrix applied to screen-down, so a body that falls over bleeds across its flank. Hit tests also map through the
  inverse.
- **Wounds:**
  - Bullets: the entry is the first body pixel on the line, the exit the last. Exits are larger and throw spatter
    forward, and entries spray back toward the shooter.
  - Cuts are grazes along the slash. Blunt blows bruise, sometimes split the skin, and dent the limb.
  - Arteries are hit by chance per limb.
- **Emission:** per wound, a seeded RNG, Ornstein-Uhlenbeck flow noise and a heartbeat with jitter. The flow splits
  into seep, gush and pulsed jet. Wounds clot and close; with no heartbeat they only ooze.
- **Body flow:** the thin-film law, with Carreau shear-thinning viscosity (μ0 = 56 mPa·s, μ∞ = 3.45 mPa·s,
  λ = 3.313 s, n = 0.3568), cooling, and clotting that stiffens it.
  - Blood must beat skin adhesion before it runs, and wetted skin runs more easily, so new blood follows old paths.
  - Undersides hang a bead and drip.
- **Drops in the air:** semi-implicit Euler with quadratic drag from each drop's terminal velocity (the Gunn and
  Kinzer fit, vt = 9.65 − 10.3·e^(−0.6d)). Drops land on other bodies and strike walls, where large ones run down the
  face.
- **Impacts:** K = √We·Re^¼ chooses spot, scalloped drop, spines or satellites, and shallow impacts give elongated
  stains. Variant stains come from shuffled bags.
- **Pools:** liquid, gel and dried blood on a 2 px floor lattice. They flow by the thin-film law with contact-line
  pinning, clot and dry. They are drawn as soft blobs that the plane master thresholds into one crisp outline, with
  subtle Elias waves in blood under 60 s old when someone walks through.
- **Feet:** they pick up blood from pools and the blood room and print alternating shoe prints.
- **Blood per part:** a body's 5 L is shared out by part size. A living body bleeds from all of it. A severed piece
  or a corpse only bleeds from the wounded part's share, so it runs dry.
- **Ledger:** every millilitre is booked (released, airborne, on bodies, floor liquid, gel, dried, stained, boiled,
  lost). The Stat panel shows the balance.
- **Burning:** non-player bodies in fire char gray and black, then black, with a per-pixel hash so the char looks
  mottled. Blood boils off bodies and floors.

### Dismemberment and gibbing

- **Three independent primitives:**
  - `BloodSever` cuts parts off as a thrown, spinning, bouncing piece that bleeds.
  - `BloodDestroy` blows parts apart into a radial spray, gore stains and a bleeding stump.
  - `BloodBurst` sprays blood all round and pours a pool.
- **Gibbing** combines all three. `Gib-dummy` offers a full gib, exploding the head, or cutting or blowing off a limb.
- **Dynamic cuts** (`BloodCutLimb`): a slash line divides an arm or leg anywhere along it, at any angle. The body
  pixels past the line, and what hangs below, become the falling piece. Both faces open as arterial wounds.
  - Rendering uses 16 pre-made half-plane alpha masks: the stump keeps one side, and a copy of the limb on the piece
    keeps the other.
  - Each limb takes at most 6 cuts.
- **Slices** (`BloodSlice`): a line clean through a whole body or a piece, at any angle. The side with less of the
  body falls as one piece; every limb the line divides is masked on both sides, and blood sprays from all along both
  cut faces and over anyone near. Through the head or the chest is death. Pieces can be sliced again.

### Players and combat

- **Health:** shown over every head. Every damage type applies between players: bullets, cuts, blows, fire, blood
  loss, burns and dismemberment. A player's own fire is excluded.
- **Swords:** two lie in the spawn room; walk over one to pick it up, and a taken spot gets a new one after 20 s.
  - Holding the right button and dragging draws a slash line on your own screen only. The line is capped at 40 px,
    with a 1 s limit and a 0.6 s cooldown.
  - On release the slash cuts the first body in reach that the line crosses, with a 40% chance of a dynamic cut along
    the line.
- **Death and respawn:** a dead body falls 90° to one side. `Respawn` makes you a new person at spawn, while the old
  body stays as a corpse with its wounds and blood. A gibbed player respawns at once and their pieces stay.
- **Test dummy:** an NPC by spawn, with `Respawn-dummy` to bring a fresh one.

### Force fields

`forces.cpp`: circles on the floor that every simulation asks about the things it moves — liquid and energy
droplets, flames, blood drops in flight and severed pieces. Attract (an inward pull with a swirl, so things spiral
in), Repel, Stasis (motion stops inside) and Core (a spring that keeps an orb's energy a round ball, and carries it
along as the orb moves).

### Limitless

Walk over the purple orb in the field: a `Limitless` tab, keys 1–5 at the mouse, and a guide on screen.

- **Energy fluid:** red, blue and purple energy are liquid kinds, simulated like water and fading over their lives;
  where they crowd they build up into solid colour. Red and blue droplets that touch mix into purple.
- **1 Red:** charges at the hand, flies steering after the mouse, and bursts: a repel field, an energy shower,
  sparks, fire, a hole in the walls, heavy damage and limbs torn off by how exposed each is.
- **2 Blue:** flies to the mouse and holds as a vortex for 3 s, drifting after the cursor; it pulls in liquids,
  flames, blood, pieces and players, eats walls, then implodes.
- **3 Hollow Purple:** red and blue converge into a black-hole sphere (a black horizon, a photon ring, purple
  accretion arms) that flies through everything, erasing walls, liquids, fire and exactly the part of any body it
  overlaps. A Red orb that meets a Blue one fuses into Hollow Purple on the spot.
- **4 Infinity:** a toggle on a meter; thin lines stream out of the body, and bullets, flames, drops and pieces stop
  in the air near you. Nothing hurts, cuts or erases you while it is up.
- **5 Purple Explosion:** thrown, it charges as a growing black hole fed by red and blue, then blasts a crater.

### Shrine (Sukuna)

Walk over Sukuna's Finger, south of the orb: a `Sukuna` tab and its own guide. Each move's name pops up over the
caster; the cuts themselves are thin lines that are gone in a moment, leaving a faint scar, and their impact is what
they cut.

- **Dismantle:** right-drag a line anywhere on screen; on release it is cut at once, through walls (a slit), liquids,
  fire, bodies and pieces. Key 1 cuts across the line of sight at the mouse.
- **Dismantle Rush:** 14 cuts in about a second, fanned at the mouse.
- **Cleave:** the nearest body in front is marked by a red net, then cut by four crossing slashes. **Cleave Rush:**
  five of them.
- **■ Open (Divine Flame):** fire gathers at the hand while a bow of fire is drawn (its string pulled into a V, the
  arrow sliding back); the view widens. A tap shoots the normal arrow; held up to 10 s, the bow, the arrow, its trail
  and the explosion grow with it. The explosion is a fireball, burning ground, shock rings and a crater; at full
  charge it takes out about half the map (whole wall tiles inside the blast become floor at once, only the rim is
  broken block by block).

### Sandevistan (debug)

`Sandevistan` in the Commands tab, or K, toggles it.

- **Stopped time:** while anyone has it on, `LiquidStep` steps only sight and light (`TimeStop`). Liquids, fire,
  steam, blood, severed pieces, the powers' orbs and the fields' lives all wait where they are, and resume as they
  were.
- **Hanging bullets:** a bullet fired during the stop flies 3 ticks (66 px), then hangs in the air until time runs.
- **The frozen:** everyone without one running cannot walk, click, drag, use powers or be knocked back. Damage they
  take is held and lands all at once when time runs again. Someone frozen in another's stop can start their own.
- **Its user:** moves 1.5× as fast, under a green-gold screen tint (the frozen see a drained one). While moving they
  leave afterimages: snapshots of their limbs drawn as additive neon silhouettes, cycling through six colours. They
  stay where they were left until the Sandevistan is switched off, then all fade over 0.6 s (at most 600 a user; past
  that the oldest go first).

### Nextbot

`Spawn-nextbot` (Commands tab) puts a nextbot on an open tile at least 10 tiles away; `Remove-nextbots` clears them.

- A flat picture that chases the nearest living player at 5 px a tick, a little faster than walking, and gibs whoever
  it touches. Infinity keeps it off, and stopped time holds it.
- **Pathing:** a breadth-first search over the open tiles from its target's tile, redone every 0.3 s. It heads for the
  neighbouring tile nearer the target, or straight at them once close. Which tiles are open is reread every 2 s, so
  drilled and blasted walls open new ways.
- **Picture:** `icons/nextbot.png` if supplied (see Media), else a generated placeholder face. The one caught sees it
  fill their screen for a moment.

### Ragdolls

Bodies fall over, get thrown, lie, writhe, crawl and get back up. `src/ragdoll.cpp` simulates each one's skeleton in
the plane of its sprite (down the sprite is down to the floor, across it is east-west) and poses its limbs. It is an
active ragdoll in the manner of GMod's Artagdoll, with life and death kept in DM: DM decides when a body goes down,
how hard its muscles work and when it gets up or dies, and the skeleton acts it out.

- **Skeleton:** 15 points (Verlet, 4 substeps a tick) joined by bones measured from `icons/body.dmi`: a rigid torso,
  head, upper arms and forearms, thighs and shins, with joint limits, gravity, and the floor at the feet' line with
  friction. Each limb is drawn by its bone (its transform written only when it moves a pixel or a few degrees).
- **Going down:** a hard push (a blast or a power's knockback), most single hits of 30 or more, or `Ragdoll` / R. Below
  20 health, or with a leg gone, a body cannot stand: it stays down and crawls (WASD, 1 px a tick), arms reaching
  out in turn. Downed bodies do not walk, dance, attack or use powers.
- **Downed:** while still high it stumbles: it fights to stay up, arms out, legs trying to step, and gives way over a
  second or so. On the floor it writhes (knees drawn up, arms moving), and a hand finds the latest wound and holds it.
  How hard it all works follows health. The muscles pose the body without moving it (no net push or turn), so a body
  writhing on the floor neither swims across it nor rolls over; on the floor it slides only just after a push.
- **Getting up:** after its time down (3 s or more, longer the harder the push), when it can stand, the skeleton is
  drawn back to standing over 0.7 s and the limbs return to the normal animation. Knocked down again while rising,
  it falls again.
- **Death:** the body falls (the old 90 degree turn is gone). Awake at the end it struggles for about 2 s, weaker each
  moment, then goes limp; a lost head or a hit of 60 or more kills it limp at once. A corpse settles and then sleeps
  (no cost) until something hits it.
- **Hits:** a bullet, cut or blow shoves the struck limb where it is drawn. Blood knows each limb's pose: it runs
  downhill on every limb as it lies, drops leave from where the limb is, and shots hit the limb where it is drawn.
  A part cut off a ragdoll flies off as a piece; the rest of the skeleton carries on without it.
- The body drags its mob along when it falls sideways (a lying body is longer than it is tall), up to 4 px a tick and
  never through walls. Stopped time (Sandevistan) holds ragdolls still.

### Character, dances and the NO screen

- **Limb body:** 13 parts plus hair and glasses, with joints, a walking swing, and short hairstyles for
  `Change-hair`.
- **Dances:** animations converted from a Garry's Mod addon (SourceIO-based `.mdl` parsing). Speed scales with dance
  length.
  - Everyone sees the dancer at normal size.
  - Only the dancer sees themselves 8× bigger, through a screen object holding the same limbs, with spinning rings
    as client-only images and a blurred, blue-tinted background that clears when the dance stops.
- **NO screen:** a corner character nodding "NO." over a scrolling page. BYOND logos bounce with C++ physics at
  constant speed, colliding elastically with each other and the character's silhouette.

### Performance work

- **Profiling:** the Stat panel shows per-module native time, average and worst ("Native profile"). Fire shows
  flames, settled flames, objects drawn, and writes and proc calls per tick.
- **Draw culling:** nothing outside every player's 15×15 view, plus a margin, is written to BYOND, and it catches up
  when seen.
- **Pre-baked client animation** for steam, sparks, smoke, flame frame order, light flicker, bubbles and edge wobble.
- **Measured on this machine** (native step per tick at 60 ticks a second):
  - Idle with nobody watching: 1.9 ms before culling, 0.14 ms after.
  - 900 flames: 3.6 ms before, about 0.6 ms unwatched and about 1.1 ms watched.
  - About 5,000 flames over the whole map: about 0.5 ms average, 1.6 ms worst.
  - Boiling the water room: 37–41% server CPU before, 8–15% after.
- **Client:** the whole map burning cost DreamSeeker 157–170% CPU with BYOND-particle sparks and smoke, and 117–119%
  with the pre-baked loops.

### Self-tests

Start the server with `-params "selftest=<name>"`:

| Name | What it does |
|---|---|
| `1` | Shoots, cuts, strikes, kills, burns, severs, explodes and gibs dummies, cuts a limb dynamically, respawns, clears, and logs the blood ledger and module times |
| `perf` | A continuous flamethrower (`scene=boil` sets the water room on fire, `scene=inferno` the whole map; `merge=0` turns off patch merging) |
| `fire` | A shooter fires at the dummy every 5 s (catching on bodies) |
| `verbs` | The first player to join runs every verb, logged |
| `light` | Fire lights before and after a respawn |
| `powers` | An NPC casts each Limitless power at a fresh dummy (`fuse=1`: Blue then Red, fusing; `sukuna=1`: each Shrine move; `keys=1`: the joining player gets both, for driving the keys; `jet=1`: the flamethrower's cost) |

---

## Test server

Tested on a bare-metal machine:

| | |
|---|---|
| CPU | Intel Core i5-3320M (Ivy Bridge, 2012), 2 cores / 4 threads, 2.6 GHz base, 3.3 GHz boost, 3 MB L3 |
| RAM | 2 GB |
| Disk | 435 GB ext4 |
| OS | Debian GNU/Linux 13 (trixie), kernel 6.12 |

Observed during active play: about 67 MB RAM and about 86% of one core.

---

## Layout

| Path | What |
|---|---|
| `sim.dme` | All DM code: world, input, objects, verbs, game rules |
| `src/api.cpp` | The byondapi exports DM calls, and the per-module profiler |
| `src/byond.h`, `src/liquid.h` | Shared helpers (values, var IDs, the solid map, view culling) and module interfaces |
| `src/particles.cpp` | Particle liquids, water surface, boiling, droplet and bubble pools |
| `src/pipes.cpp`, `src/waves.cpp` | Turf water; wave-pool ripples |
| `src/fire.cpp`, `src/vapor.cpp` | Fire; steam |
| `src/blood.cpp` | Wounds, body flow, drops, impacts, pools, footprints, bullets, cuts, dismemberment |
| `src/light.cpp`, `src/fov.cpp` | Lighting; field of view |
| `src/dig.cpp`, `src/maze.cpp`, `src/nophys.cpp` | Drill; maze and field; NO-screen logo physics |
| `src/forces.cpp`, `src/powers.cpp` | Force fields; Limitless and Shrine |
| `src/ragdoll.cpp` | Ragdolls: skeletons, muscles and behaviours, limb poses |
| `tools/icons.cpp` | Generates every procedural sprite (fire, steam, sparks, smoke, light, stains, masks…) |
| `tools/build_body.py`, `tools/convert_dance.py` | Builds the limb and hair sprites; converts dance animations |

## Credits and sources

- **Liquids:**
  - S. Clavet, P. Beaudoin and P. Poulin, "Particle-based Viscoelastic Fluid Simulation" (SCA 2005); constants from
    github.com/hongru/fluid.
  - Hugo Elias's 2D water ripple algorithm.
  - The virtual-pipes shallow-water model.
- **Field of view:** Albert Ford, symmetric shadowcasting (CC0).
- **Fire:** Fabien Sanglard, "How DOOM fire was done" (algorithm and palette).
- **Blood:**
  - zblood ("Physics Blood for NPC Rework", Garry's Mod) for the blood design.
  - The Carreau blood-viscosity constants as used there.
  - Gunn and Kinzer fall speeds, as fitted by Atlas, Srivastava and Sekhon (1973).
- **Maze:** the DFS maze, as on Rosetta Code.
- **Dance conversion:** SourceIO (MIT) for Source `.mdl` parsing.
