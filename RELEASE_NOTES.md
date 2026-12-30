The first version. It plays ZX Spectrum games from disks, tapes and snapshots.

This is a test version. So far it has only run in a simulator on a computer, so please tell us how it does on your console.

- It needs the Spectrum's ROMs in `/BIOS`: `plus3.rom` for disks, `48.rom` for most tapes and snapshots, and `128.rom` for 128K ones. They don't come with it.
- Put your games in `/ZX Spectrum` on the card, as `.tap`, `.tzx`, `.z80`, `.sna`, `.szx`, `.dsk`, `.ipf` or `.zip` files, and press A on one to play it.
- The picture has every dot in its place, with games' own tricks for more colors.
- The beeper and the sound chip play as samples.
- Press # for the menu: the Spectrum's keys, the joystick, saved states, disks and tapes.
- What a game writes to its disk goes in a file next to it. Your files are never changed.
- USB game pads and keyboards work, through a powered hub.

The plugin has no games or ROMs in it. MIT, with a part under BSD 3-Clause. THIRD-PARTY.md has the list.

Source: https://github.com/plasticbugs/parrot-plugin-zxspectrum/tree/v0.1.0
