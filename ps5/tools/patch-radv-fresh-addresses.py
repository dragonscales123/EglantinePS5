#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""GPU addresses are not used again soon, and in-place remaps are off unless asked for.

The PS5 winsys gave a new buffer object the lowest free address of its 256 GiB region: the one
freed a moment before, now with other memory behind it. In Ocarina of Time under memory pressure
two live images then showed each other's contents in 64 KiB pieces. Addresses are now handed out
in a round: one comes back only after the whole region has gone by. For the same reason
radv_ps5_eden_trim, which changes the memory behind an address in place, does nothing unless
RADV_PS5_TRIM=1. Applied after patch-radv-trim.py; patches the build export, never the checkout.
"""
from pathlib import Path
import hashlib
import sys

root = Path(__file__).resolve().parents[1]
fingerprint = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
if sys.argv[1:2] == ['--check']:
    stamp = Path(sys.argv[2])
    raise SystemExit(0 if stamp.is_file() and stamp.read_text().strip() == fingerprint else 1)
if sys.argv[1:2] == ['--digest']:
    print(fingerprint)
    raise SystemExit(0)
source = (Path(sys.argv[1]) if len(sys.argv) > 1 else
          root.parent / 'mihawk-vulkan-review/.deps/work/radv-src')
MARK = 'EglantinePS5 fresh addresses'
path = source / 'src/amd/vulkan/winsys/ps5/radv_ps5_platform.c'
edits = [
    ('''   uint32_t count;
   uint64_t *used;
};
''', '''   uint32_t count;
   uint64_t *used;
   /* Where the next search starts (''' + MARK + '''). */
   uint32_t next;
};
'''),
    ('''   uint32_t start = 0;
   while (start + count <= g->count) {
      uint32_t run = 0;
''', '''   uint32_t start = align(g->next, align_granules);
   bool again = start != 0;
   for (;;) {
      if (start + count > g->count) {
         if (!again)
            break;
         again = false;
         start = 0;
      }
      uint32_t run = 0;
'''),
    ('''      if (run == count) {
         radv_ps5_granules_mark(g, start, count, true);
''', '''      if (run == count) {
         g->next = start + count;
         radv_ps5_granules_mark(g, start, count, true);
'''),
    ('''radv_ps5_eden_trim(uint64_t want)
{
   if (!radv_ps5_trim_trylock())
''', '''radv_ps5_eden_trim(uint64_t want)
{
   static int enabled = -1;
   if (enabled < 0) {
      const char *text = getenv("RADV_PS5_TRIM");
      enabled = text && text[0] == '1';
   }
   if (!enabled || !radv_ps5_trim_trylock())
'''),
]
text = path.read_text()
if MARK not in text:
    for old, new in edits:
        if text.count(old) != 1:
            raise SystemExit(f'pinned anchor changed ({text.count(old)}x): {old.strip().splitlines()[0]!r}')
        text = text.replace(old, new)
    path.write_text(text)
    receipt = root.parent / 'mihawk-vulkan-review/.deps/native/radv-release/PROVENANCE.txt'
    if source.resolve() == (root.parent / 'mihawk-vulkan-review/.deps/work/radv-src').resolve() and receipt.exists():
        receipt.replace(receipt.with_suffix('.base.txt'))
print('RADV fresh addresses: a freed GPU address comes back last; in-place trim only with RADV_PS5_TRIM=1')
