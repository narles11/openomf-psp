# PSP Development Build

The current PSP target uses SDL2 audio and the PSP video renderer
(`src/video/renderers/psp/`). It is intended for developers testing the port.

The PSP renderer composites sprites on the CPU (`soft_compositor.c`), doing the
work of the OpenGL3 renderer's shaders, and uses the GE only to scale the
320x200 picture to the 480x272 screen. Each frame goes to the GE as 8-bit
palette indexes with a 256-colour palette (the GE looks up the colours), which
is why the PSP build uses the standard palette (`USE_EXTENDED_PALETTE=OFF`; the
1024-colour palette is only for mods). A frame that needs colours past the
first 256 is sent as full colours instead. With the default `aspect` setting the
picture keeps its 4:3 shape (362x272 with black side bars); `aspect=1`
stretches it. `scaling_mode=1` turns on bilinear filtering. The renderer
keeps its average time per frame for every 300 frames in memory, and writes the
last 30 minutes of them to the log when the game closes (HOME > Quit). It does
not write them during play, because writing to the Memory Stick can make a fight
stutter.

Settings are saved to `PSP/GAME/OpenOMF/OpenOMF/openomf.conf` (`USE_CONFUSE=ON`),
so the game remembers the last tournament pilot and the display options.
Player one always uses the PSP's own buttons, whatever the file says.

`tools/psp_compositor_check/run.sh` compares the software compositor with the
OpenGL3 renderer, pixel by pixel, on a Linux desktop.

Install the PSP SDK, a host C compiler, SDL2 development headers, CMake and
`unzip`. Set `PSPDEV` and add `$PSPDEV/bin` to `PATH`.

Before configuring, put the PSP icon from the
[official OpenOMF icons](https://www.omf2097.com/pub/files/omf/openomf-icons.zip)
at `build/psp/icon0.png`. CMake requires that file but does not download it;
CI prepares it automatically. Alternatively, pass
`-DOMF_PSP_ICON_PATH=/path/to/icon0.png` to `psp-cmake`.

```sh
cmake -S . -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DUSE_MINIUPNPC=OFF -DUSE_NATPMP=OFF \
  -DUSE_CONFUSE=OFF -DUSE_ZIP=OFF -DENABLE_MODMANAGER=OFF \
  -DOMF_AUDIO_BACKENDS=null -DOMF_VIDEO_RENDERERS=null
cmake --build build/host --target build_languages --parallel
psp-cmake -S . -B build/psp -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DUSE_MINIUPNPC=OFF -DUSE_NATPMP=OFF -DUSE_ARGTABLE=OFF \
  -DUSE_CONFUSE=ON -DUSE_ZIP=OFF -DENABLE_MODMANAGER=OFF \
  -DBUILD_LANGUAGES=OFF -DOMF_AUDIO_BACKENDS=sdl \
  -DOMF_VIDEO_RENDERERS=psp -DUSE_EXTENDED_PALETTE=OFF \
  -DOMF_STRIP_GNU_BINARIES=OFF
cmake --build build/psp --parallel
sh packaging/psp/package.sh build/psp build/host/resources
```

The host build generates the language files from the current source. The PSP
build produces `build/psp/EBOOT.PBP`; packaging adds the game data and languages
to `build/psp/openomf-psp.zip`. To test, copy
`build/psp/PSP/GAME/OpenOMF/` to `PSP/GAME/` on a PSP or PPSSPP Memory Stick.

## Network play over Wi-Fi (router)

Two consoles on the same Wi-Fi network can fight each other with NETWORK PLAY.
For ad hoc play (console to console, no router), see the next section.

1. On each console, save a Wi-Fi connection in the console's own
   Settings > Network Settings > Infrastructure Mode.
2. Open NETWORK PLAY. The game joins the connection shown next to WI-FI
   (left/right picks another one) and shows the console's address when it is
   connected. CONNECT TO SERVER and START SERVER stay off until then. The
   choice is saved as `net_psp_wifi_config`.
3. One player picks START SERVER. It listens on port 2097 (`net_connect_port`)
   unless `net_listen_port_start` is set, shows its address, and announces the
   game to the network once a second (UDP broadcast to port 2098).
4. The other player picks CONNECT TO SERVER. When it hears the announcement it
   fills in the address and port and moves to CONNECT. If it does not, enter
   the address shown on the host with the d-pad: up/down changes a character,
   left/right moves.

The internet lobby is hidden on the PSP for now. Code: `src/platform/psp_wifi.c`
(joining the Wi-Fi) and `src/game/utils/lan_discovery.c` (finding games).

Two PSP SDK problems affect networking, and the build works around both
(see the PSP section of `CMakeLists.txt`):

- The SDK's `recvmsg()` (libcglue) receives a message but reports 0 bytes, so
  ENet never saw anything arrive. `src/psp_recvmsg.c` replaces it.
- When a PSP system library is pulled into the link twice, its import table
  is split and the console calls the wrong functions. ENet and cglue are
  linked first, and functions asked for late are requested with `-u`. PPSSPP
  prints "Unknown syscall" at load time when this goes wrong.

Tested in PPSSPP: two emulated PSPs join the (emulated) Wi-Fi, the joining one
finds the host by itself, and both reach the network pilot selection screen.

## Network play over ad hoc (no router)

The last choice next to WI-FI on the NETWORK PLAY screen is AD HOC. Picking it
on both consoles puts them in the same ad hoc group (`OMF2097`); START SERVER
and CONNECT TO SERVER then work as above, and joining finds the host by itself.

Underneath, nothing above the sockets changes. The link step redirects ENet's
socket and address functions (`-Wl,--wrap=...`, see `CMakeLists.txt`) to
`src/platform/psp_adhoc_socket.c`. While ad hoc is off it passes every call on
to ENet. While it is on, sockets are the PSP's ad hoc datagram (PDP) sockets,
which send to a MAC address instead of an IP address: each console gets an
address that looks like an IP address, made from the last four bytes of its
MAC address, and `255.255.255.255` reaches the whole group. `psp_wifi.c` starts
and stops ad hoc mode; ad hoc and Wi-Fi (infrastructure) cannot run at once.

Tested in PPSSPP with two instances (`--instance 1 --adhoc-server` and
`--instance 2`), and between a PSP Go and a PS Vita running Adrenaline: the
joining one finds the host and a match is played.

The ad hoc radio carries far fewer packets than a router. Sending too many does
not fail: they queue up and the round trip grows to seconds. So the shim sends
everything for one place as one packet, and `net_controller.c` paces its
heartbeats on the PSP.
