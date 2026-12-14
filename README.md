# Debris Spawner

A dockable Radiant plugin for **Call of Duty: Black Ops III Mod Tools** that spawns complete, properly linked zombie debris, doors, window barriers, traversals, and zombie spawners in one click.

## Features

- **5 Door Types**: Flying debris (`zombie_debris`), sliding & swinging doors (`zombie_door`), power doors (`electric_door`), and double-sided debris.
- **Multi-Model Piles & Selection Picker**: Comma-separated models for debris piles (with optional randomization) or copy model/scale/yaw from any selected `script_model`.
- **Smart Map Scanning & GSC Flag Reader**: Auto-increments `debrisN` numbering, reads `add_adjacent_zone` flags from `scripts\zm\*.gsc` (or a custom GSC path), remembers your flag choices, and offers a one-click **Copy GSC line** button.
- **Doorway Gap Fitting & Live Resize**: Auto-fit clip & trigger sizes between 2 selected wall brushes, plus post-spawn resizing and a **Door Audit** health check.
- **Barriers & Traversals Tab**: Includes 34 embedded window barriers (BO1, BO2, BO3, BO4-BOCW, WAW), 38 traversals, and smart zombie spawner placement that copies KVPs from existing zone spawners.
- **Presets & One-Step Undo**: Save/load/delete presets in `DebrisSpawner.ini` and undo any spawned setup with one `Ctrl+Z`.

## Requirements

- **MTPlugins 1.1.0+**

## Building

Open `DebrisSpawner.vcxproj` in Visual Studio (`Release | x64`) or run `build.bat`.
