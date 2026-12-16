# system-panel

Persistent graphical control panel for the PUNos GUI profile.

- Draws a four-page interface (Status, Camera, Settings, About) with an
  internal 5x7 bitmap font scaled per element. No font files are required.
- Stores `boot.count`, `ui.accent` and `ui.refresh.seconds` in
  `/data/punos/system.db` through `libdb` on the ext4 `/data` volume.
- Connects to `camserv` over `/run/punos/camserv.sock`, subscribes with the
  v1 inline protocol (YUYV) and converts frames to RGB directly into the
  software framebuffer.
- Refreshes with an `appframework` timer whose period comes from the stored
  setting; touch events change the active page, accent colour and refresh
  interval, and keyboard `1`..`4` select pages.

Build from the repository root:

```bash
make -C System/ApplicationLayer/panel
```

The GUI initramfs profile installs it as `/punos/bin/system-panel`. The
`shell` service launches it through `appserv` when `gui` (or `run
system-panel`) is entered on the console; automated capture is driven by
`System/scripts/run-qemu-graphics.sh`.
