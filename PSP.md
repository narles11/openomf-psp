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
stretches it. `scaling_mode=1` turns on bilinear filtering. Every 300 frames
the renderer logs its average time per frame.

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
