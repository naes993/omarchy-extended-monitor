# Extended Monitor for Omarchy

Turn an old iMac running Omarchy into a 4K extended display for a MacBook. Drag a window onto the iMac and keep using the MacBook's keyboard and trackpad. The iMac can still run its own Linux apps on other workspaces.

This is an experimental, unofficial companion to [TailRemote](https://github.com/LewisOrton/tailremote) by [Lewis Orton](https://lewiso.com/about). TailRemote creates the virtual display and streams the video. This project adds a native Wayland viewer and an optional macOS pointer helper. It leaves the TailRemote app unchanged.

## Why the pointer feels different

When the pointer travels inside the video, moving it over a line of text means waiting for the next video frame. The [Mac helper](native/pointer.m) sends the pointer position, shape and hotspot separately. The [viewer](native/pointer.hpp) can redraw the pointer on top of the last decoded frame while the next one is still being encoded. Dragged windows and text highlights still move at the video rate.

To feel the difference, move the Mac pointer over small text, press **C** on the Linux keyboard, then try again. You can switch back without reconnecting.

The prototype ran on an Apple silicon MacBook with TailRemote 2.0.0 and a 27-inch Intel iMac running Omarchy over wired Ethernet. The iMac displayed a 3840 × 2160 stream. The desktop was extended over the network, with no video input cable required.

## Try the viewer

Use two trusted devices on the same Tailscale network. Start TailRemote on the Mac, grant screen recording, and verify its HTTPS address is reachable from Linux. Close other virtual display sessions before starting. The launcher checks the host certificate and expects a ts.net URL.

Use Omarchy with a Lua-based Hyprland, Wayland, Python 3.11+, the Tailscale CLI, a C++20 compiler, make, pkgconf, libdatachannel with media support, FFmpeg, SDL3, libepoxy, wayland-protocols, libdrm and libva. The receiver requires VA-API decoding and NV12 DMA-BUF export on `/dev/dri/renderD128` plus EGL import. There is no software decoder.

From the project root on Linux, replace the example address with the Mac's TailRemote origin.

```sh
make -C native
mkdir -p ~/.config/extended-monitor
printf '%s\n' 'https://mac.example.ts.net:7443' > ~/.config/extended-monitor/host
python3 native/launch.py --check
python3 native/launch.py
```

The check reads status without creating a display. The viewer opens full-screen on workspace 6. Arrange the new display in macOS System Settings → Displays. The Mac sees a 2560 × 1440 HiDPI desktop even when you change video profiles. Use the Linux keyboard for viewer controls.

| Key | Action |
| --- | --- |
| 3 | 3840 × 2160 HEVC, default |
| 2 | 3072 × 1728 H.264 |
| 1 | 2560 × 1440 H.264 |
| C | Compare separate and embedded cursor rendering |
| S | Toggle sharpening |
| Esc | Close the stream and release the temporary display when safe |

For H.264 hardware, start with `--profile 1`. All profiles request 60 fps. Actual rates vary. The optional `--direct-scanout` flag temporarily enables Hyprland's global direct scanout setting when disabled. The launcher tries to restore it on exit. Local power and lock timers stay under your control.

## Add the independent pointer

The viewer uses TailRemote's embedded pointer until the optional Mac helper responds. Use macOS 13+ with Apple command line tools. On the Mac, create `~/.config/extended-monitor/peers` containing exactly two lines. Enter the Mac's Tailscale IPv4 address first and the Linux receiver's Tailscale IPv4 address second. Copy the addresses from Tailscale on each computer. Run these commands from the project root on the Mac.

```sh
mkdir -p ~/.config/extended-monitor
nano ~/.config/extended-monitor/peers
bash native/build-pointer.sh
app="$HOME/Applications/Extended Monitor Pointer.app"
"$app/Contents/MacOS/MonitorPointer" --check-config && open "$app"
```

The locally signed app runs without a window. Move the Mac pointer across text on the virtual screen and press C on Linux to compare. The viewer falls back to the video cursor if updates stop. The helper uses legacy macOS cursor APIs, so some glyphs or future OS versions may behave differently. Quit MonitorPointer via Activity Monitor before editing the configuration or rebuilding. Its executable accepts `--enable-login`, `--login-status` and `--disable-login` for optional login registration.

The helper binds UDP 47371 on the specified Mac Tailscale address and accepts subscriptions from the specified Linux IP. It relies on Tailscale for encryption and peer identity. Anyone on that trusted receiver who can reach the port can request pointer updates independently of the TailRemote session. Keep access restricted to the two devices. The helper reports position and glyph on the active, unmirrored TailRemote Display and hides the pointer elsewhere. It stops sampling shortly after subscriptions stop. The viewer sends no clicks, keystrokes or clipboard contents.

## Optional Omarchy launcher

After the manual test, quit with Esc. Run on Linux from the project root.

```sh
dest="$HOME/.local/share/extended-monitor/native"
mkdir -p "$dest" ~/.config/systemd/user ~/.local/share/applications
install -m755 native/receiver "$dest/"
install -m644 native/launch.py native/monitor.py "$dest/"
install -m644 native/extended-monitor.service ~/.config/systemd/user/
install -m644 native/extended-monitor.desktop ~/.local/share/applications/
systemctl --user daemon-reload
```

Open Extended Monitor in the launcher. Opening it again restores full-screen on workspace 6. To disconnect, use Esc or `systemctl --user stop extended-monitor`. After a connection failure check TailRemote for a leftover virtual display. Avoid replacing the display mid-session because the host reuses the virtual display ID.

## Tests

Run on Linux from the source directory.

```sh
python3 -B -m unittest discover -s tests
g++ -std=c++20 -Inative tests/pointer-loopback.cpp -o pointer-test -ldatachannel -lavutil -lavcodec
./pointer-test
```

Run the peer configuration and simulated startup tests on macOS.

```sh
clang -fobjc-arc -Wall -mmacosx-version-min=13.0 -Inative -framework AppKit -framework CoreGraphics -framework ServiceManagement tests/pointer-startup.m -o pointer-test
./pointer-test
```

## License

This companion is released under the [GNU Affero General Public License version 3](LICENSE). Install [TailRemote](https://github.com/LewisOrton/tailremote) separately. Thanks to Lewis Orton for building it. You can [support his work here](https://buymeacoffee.com/lewisorton).
