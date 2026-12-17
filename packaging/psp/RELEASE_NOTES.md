A test build of OpenOMF (One Must Fall 2097) for the Sony PSP. It is still in
development: expect bugs, and please report what you find.

## What you need

- A PSP that can run homebrew (custom firmware such as ARK-4 or PRO), or the
  PPSSPP emulator.
- A Memory Stick with about 15 MB free.

The download already includes the original One Must Fall 2097 game data, which
the original developers released as freeware.

## How to install

1. Download `openomf-psp-*.zip` below and unzip it on your computer.
2. Connect the PSP to the computer over USB (Settings > USB Connection), or put
   the Memory Stick in a card reader.
3. Copy the `PSP` folder from the zip to the top level of the Memory Stick. If
   a `PSP` folder is already there, let the computer merge them: the game goes
   into `PSP/GAME/OpenOMF`.
4. Disconnect, then open Game > Memory Stick on the PSP and start OpenOMF.

On PPSSPP, copy the same `PSP/GAME/OpenOMF` folder into PPSSPP's `PSP/GAME`
folder, or open `PSP/GAME/OpenOMF/EBOOT.PBP` from PPSSPP's Load menu.

## Known limits

- Player one uses the PSP's own buttons. Two-player play on one PSP and network
  play are not supported yet.
- Settings are saved to `PSP/GAME/OpenOMF/OpenOMF/openomf.conf`.
