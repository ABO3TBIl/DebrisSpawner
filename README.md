# Debris Spawner

**Version 1.3.0** · by **ABO3TBIl**

A dockable Radiant plugin for **Call of Duty: Black Ops III Mod Tools** that spawns complete, properly linked zombie debris, doors, window barriers, traversals, and zombie spawners in one click—all out of the box with no custom GSC required.

---

## Features

### Doors Tab
- **5 Out-of-the-Box Door Types:**
  - **Flying Debris** (`zombie_debris`)
  - **Sliding Door** (`zombie_door`)
  - **Swinging Door** (`zombie_door`)
  - **Power Door** (`electric_door`)
  - **Double-Sided Debris** (two linked triggers with shared debris & clip)
- **Smart Map Scanning & GSC Flag Reader:** Auto-scans on map load, auto-increments `debrisN` numbering, reads `add_adjacent_zone` flags from `scripts\zm\*.gsc` (or a custom GSC path), remembers your **Flag choices** / **Same flag as last door**, and includes a one-click **Copy GSC line** button.
- **Quick Cost Controls:** `<` / `>` (`-500` / `+500`) stepper buttons plus an **Auto +500** toggle to automatically increment cost after each spawn.
- **Multi-Model Piles & Picker:** Enter comma-separated models for debris piles with **Randomize pile** (varied offsets, rotations, and scales), or copy model, scale, and yaw directly from any selected `script_model`.
- **Doorway Gap Fitting:** **Fit to selected doorway gap (2 walls)** automatically sizes the clip and trigger between two selected wall brushes (default sizes: Trigger `259.5 × 287.25 × 452`, Clip `204.3 × 31 × 251`).

### Barriers Tab
- **34 Embedded Window Barriers:** Ready-to-spawn barriers across **WAW, BO1, BO2, BO3, and BO4–BOCW** styles—no external prefab files needed.
- **38 Embedded Traversals:** One-click placement for zombie traversals.
- **Smart Zombie Spawner Placement:** Scans existing `*_spawners`, `riser_location`, `spawn_location`, and `dog_location` structs in your map and copies their KVPs automatically.

### Advanced Tab
- **Fly-Up Offset Helper:** **Set fly-up from camera / selection** for flying debris destinations.
- **Door Inspector & Live Resize:** Inspect existing doors in your map, **Copy settings** from them, and resize clips or triggers after spawning.
- **Door Audit:** Run **Audit doors** anytime to check your map for missing targets, broken links, or setup issues.

### Manage Tab & Quality of Life
- **Presets & Auto-Save:** Save, load, and delete presets in `DebrisSpawner.ini`. Your last-used settings are saved automatically.
- **One-Step Undo:** Every spawned setup is wrapped in a single Radiant undo action (`Ctrl+Z`).
- **Pinned Controls:** Always-accessible **Scan map**, **Audit doors**, **SPAWN**, **Select last spawned**, and **Copy GSC line** buttons, with hover tooltips on every control.

---

## Requirements
- **Call of Duty: Black Ops III Mod Tools** (Radiant)
- **MTPlugins 1.1.0+**

---

## Installation
1. Install via **MTPlugins**, or place `DebrisSpawner.dll` into:
   ```text
   <Black Ops III>\bin\plugins\DebrisSpawner\DebrisSpawner.dll
