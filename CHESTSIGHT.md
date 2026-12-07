# ChestSight experimental build

This fork adds an optional ChestSight module to BedrockTools. Disabled by default.
Defaults: 64-block radius, yellow, 50% opacity, all five container categories and distance labels.
Uses loaded primary subchunk palettes, incremental scans, and projected HUD outlines instead of changing world blocks or player movement. Only the nearest 256 cached targets are drawn per frame; very close boxes crossing the near plane are skipped. The projection uses the camera quaternion and FOV captured by existing Motion Blur hooks, so screen alignment is not yet verified on a device. The first scan can take multiple seconds on slower phones. Test in your own world or where permitted. Keep a backup of the official mod; do not install both copies at once.
Build via the existing Build workflow on the chestsight-experimental branch. Download the BedrockTools-levipack artifact from a successful run and extract the .levipack file.
