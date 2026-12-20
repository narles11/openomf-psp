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

## Two-player network play over Wi-Fi

Two PSPs on the same Wi-Fi network (the same router) can fight each other.

1. On each PSP, save your Wi-Fi in the PSP's own Settings > Network Settings >
   Infrastructure Mode.
2. In the game, open NETWORK PLAY. The game connects to the Wi-Fi shown next to
   WI-FI (press left/right to pick another one) and shows the PSP's address
   once it is connected.
3. One player picks START SERVER and waits.
4. The other player picks CONNECT TO SERVER. It should find the first PSP by
   itself. If it doesn't, type in the address shown on the first PSP with the
   d-pad (up/down changes a character, left/right moves), then pick CONNECT.

So far this has only been tested with two PSPs in the PPSSPP emulator, which
reach the pilot selection screen together. Reports from real consoles are
very welcome.

## Two-player ad hoc play (no router)

Two PSPs near each other can also fight without a router. On the NETWORK PLAY
screen, press left/right next to WI-FI until it shows AD HOC on both PSPs, and
wait for AD HOC READY. Then one player picks START SERVER and the other picks
CONNECT TO SERVER, as above. The PSP's WLAN switch must be on.

This has been tested in the PPSSPP emulator. Whether it works under Adrenaline
on a PS Vita is not known yet.

## Known limits

- Internet play is not supported yet.
- Two players on one PSP is not supported.
- Settings are saved to `PSP/GAME/OpenOMF/OpenOMF/openomf.conf`.
