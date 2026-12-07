# ChestSight experimental build

This fork adds an optional ChestSight module to BedrockTools. Disabled by default.
Defaults: 64-block radius, yellow, 50% opacity, all five container categories and distance labels.
Uses loaded primary subchunk palettes, incremental scans, and projected HUD outlines instead of changing world blocks or player movement. Only the nearest 256 cached targets are drawn per frame; very close boxes crossing the near plane are skipped. The projection uses the camera quaternion and FOV captured by existing Motion Blur hooks, so screen alignment is not yet verified on a device. The first scan can take multiple seconds on slower phones. Test in your own world or where permitted. Keep a backup of the official mod; do not install both copies at once.
Build via the existing Build workflow on the chestsight-experimental branch. Download the BedrockTools-levipack artifact from a successful run and extract the .levipack file.

## Hide Opened Containers
Optional toggle, off by default. While ChestSight is active, a block interaction followed by a container-screen open within two seconds records the container's coordinate and type. With the toggle on, recorded containers are excluded from highlights and labels; turning the toggle off reveals them again. The list is memory-only, scoped to the current level and dimension, and cleared on leaving or changing dimensions. It is retained when ChestSight is disabled and re-enabled in the same world, but openings while disabled are not tracked. Double chests currently record only the interacted half; replacement at the same coordinate and type can remain hidden until the list resets. Correlation is heuristic, and still needs in-game validation.
