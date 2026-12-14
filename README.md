# Extended Monitor for Omarchy

**Give an old iMac a second job as a 4K display for your MacBook.**

Drag a Mac window onto the iMac, keep typing on the MacBook, and use its trackpad to select text. The Mac desktop lives on **Omarchy workspace 6**. Switch to workspaces 1–5 for Linux apps and come back without disconnecting.

[How the pointer works](#how-the-pointer-works) · [Quick start](#quick-start) · [Landscape lock](#landscape-lock) · [Controls](#controls) · [Troubleshooting](#troubleshooting)

This experimental companion uses [TailRemote](https://github.com/LewisOrton/tailremote) by [Lewis Orton](https://lewiso.com/about) to create and stream an extra macOS display. It adds a native Wayland viewer and an optional Mac pointer helper. Both run alongside the unmodified TailRemote app.

**Tested setup** · Apple silicon MacBook · TailRemote 2.0.0 · 27-inch Intel iMac running Omarchy · Wired Ethernet

## How the pointer works

Imagine moving the cursor between two letters in a document. When the cursor is part of the video, you have to wait for the Mac to capture and encode a new frame, send it across the network, and let the iMac decode it. Even on a fast connection, that delay can make the mouse feel *floaty*.

**The iMac can draw the cursor before the next video frame arrives.** With the helper running, the picture and the pointer travel separately over Tailscale.

```mermaid
flowchart LR
    A["TailRemote on Mac"] -->|"Desktop video · WebRTC"| B["Latest decoded frame"]
    C["Mac pointer helper"] -->|"Position and shape · UDP"| D["Local cursor"]
    B --> E["Omarchy viewer"]
    D --> E
```

1. **The Mac handles input.** You move the Mac's mouse or trackpad. macOS decides where the pointer is and what you click. The viewer sends no clicks, keystrokes or clipboard contents.
2. **The helper tracks the pointer.** The helper sends the pointer's position as a fraction of the virtual display's width and height. When the arrow changes to an I-beam over text, it also sends the new cursor image and its *hotspot*, the exact point macOS uses for a click.
3. **The iMac draws one cursor.** The viewer asks TailRemote to leave the cursor out of the video. It scales the coordinates to the screen, aligns the hotspot, and draws the cursor over the latest frame. When the pointer leaves the virtual display, the overlay disappears.

This makes it easier to aim between letters. When you drag a window or select text, the window or highlight can still trail the pointer slightly because it travels in the video.

> [!TIP]
> **Compare both modes in the same document.** With the helper running, move the Mac pointer slowly across a line of small text. Press <kbd>C</kbd> on the **Omarchy keyboard** to switch to the embedded cursor and repeat. Press <kbd>C</kbd> again to switch back. The stream stays connected.

<details>
<summary>Inside the pointer protocol</summary>

The [viewer](native/pointer.hpp) sends a subscription with a random per-launch token every 300 ms. The [Mac helper](native/pointer.m) sends the cursor image separately from its position. Each position update carries just 28 bytes of UDP payload.

| Message | What it does |
| --- | --- |
| `MON1` | Starts or renews the subscription from the configured Linux peer. |
| `POS1` | Carries a sequence number, coordinates scaled to 0–65535, and display availability. Hidden coordinates tell the viewer to remove the overlay. |
| `IMG1` | Carries a fragment of the cursor image, its dimensions and hotspot. The viewer waits for all fragments before replacing the image. |

The [receiver](native/receiver.cpp) checks for a fresh position just before [drawing](native/surface.hpp). If position updates stop for about 550 ms, it asks TailRemote to put the cursor back in the video. It switches back automatically when the helper recovers, unless you've selected the embedded cursor. The helper stops sampling about 1.1 seconds after the last subscription.

</details>

## Quick start

### 1. Check both machines

| Component | Requirements |
| --- | --- |
| **Mac** | Start [TailRemote](https://github.com/LewisOrton/tailremote#quick-start), allow Screen Recording, and close other virtual display sessions. The optional helper needs macOS 13+ and Apple's Command Line Tools. |
| **Omarchy** | Wayland, Lua-based Hyprland, Python 3.11+, the Tailscale CLI and a GPU with VA-API decoding, NV12 DMA-BUF export on `/dev/dri/renderD128` and EGL import. Hardware decoding is required. |
| **Network** | Both devices on the same trusted Tailscale network. Verify that you can open the Mac's TailRemote HTTPS address from Omarchy. The launcher expects a `ts.net` hostname and a valid certificate. |

Clone the project on Omarchy. If you want the independent cursor, clone it on the Mac too. Run the commands below from the project root on the indicated machine.

```sh
git clone https://github.com/naes993/omarchy-extended-monitor.git
cd omarchy-extended-monitor
```

### 2. Start the viewer on Omarchy

Build dependencies include a C++20 compiler, make, pkgconf, libdatachannel with media support, FFmpeg, SDL3, libepoxy, Wayland, wayland-protocols, libdrm and libva.

Replace the example URL with the Mac's TailRemote address, including the port. The `--check` command reads the host status without creating a display.

```sh
make -C native
mkdir -p ~/.config/extended-monitor
printf '%s\n' 'https://mac.example.ts.net:7443' > ~/.config/extended-monitor/host
python3 native/launch.py --check
```

If the check succeeds, start the viewer. For a GPU that only decodes H.264, add `--profile 1`.

```sh
python3 native/launch.py
```

On the Mac, open **System Settings → Displays → Arrange**. Place **TailRemote Display** where the iMac sits on your desk. Move the Mac pointer across that edge and drag a window over. You can use the embedded cursor without installing the helper.

### 3. Add the optional pointer helper on the Mac

Create a file with **two lines**, each containing a Tailscale IPv4 address. Put the **Mac first** and the **Omarchy machine second**. You can copy both addresses from Tailscale.

```sh
mkdir -p ~/.config/extended-monitor
nano ~/.config/extended-monitor/peers
```

Build the app, check the addresses and launch it. The locally signed helper runs without a window. The viewer picks it up automatically.

```sh
bash native/build-pointer.sh
app="$HOME/Applications/Extended Monitor Pointer.app"
"$app/Contents/MacOS/MonitorPointer" --check-config && open "$app"
```

> [!IMPORTANT]
> The helper listens on UDP port `47371` at the configured Mac Tailscale address. It relies on Tailscale for encryption and peer identity. Any process on the allowed Linux peer with access to that port can request pointer updates independently of a TailRemote session. Only configure a receiver you trust. Pressing <kbd>C</kbd> changes how the cursor is drawn. Quit **MonitorPointer** in Activity Monitor to stop sharing pointer updates.

## Landscape lock

Left a window on the iMac? Open **TailRemote Display** from your iPad to get to it. TailRemote can resize the shared desktop to a tall, narrow shape even with the iPad in landscape. Both screens may briefly show that layout.

**Landscape lock is on by default.** While the Omarchy viewer is connected, it checks the virtual display about every two seconds. If TailRemote reports a restorable portrait or square resize, the viewer brings back the last landscape dimensions and HiDPI setting. Other landscape sizes stay as selected. The lock follows the viewer across reconnects and profile switches.

The lock leaves physical monitors and iPad rotation settings alone. A resize can briefly move windows, and repeated corrections are limited to one every ten seconds. Closing the Omarchy viewer stops the checks. To allow portrait mode for a session, start the viewer with the lock disabled.

```sh
python3 native/launch.py --no-landscape-lock
```

Already installed the desktop launcher? After updating the repository, close the viewer when convenient and copy the updated launcher from the project root on Omarchy. The change takes effect at the next launch.

```sh
install -m644 native/launch.py "$HOME/.local/share/extended-monitor/native/"
```

## Controls

Use the **Omarchy keyboard** with the viewer focused. The Mac keyboard and trackpad continue to control Mac apps.

| Key | Action |
| --- | --- |
| <kbd>3</kbd> | **Sharp** · 3840 × 2160 HEVC, the default |
| <kbd>2</kbd> | **Balanced** · 3072 × 1728 H.264 |
| <kbd>1</kbd> | **Fast** · 2560 × 1440 H.264 |
| <kbd>C</kbd> | Switch between independent and embedded cursor rendering |
| <kbd>S</kbd> | Toggle sharpening |
| <kbd>Esc</kbd> | Disconnect and release the temporary display when safe |

The Mac desktop starts at **2560 × 1440 HiDPI**. Switching profiles reconnects the video while preserving the window layout. Each profile requests 60 fps. Actual frame rates depend on the hardware and what's moving on screen.

<details>
<summary>Optional startup and display settings</summary>

**Mac login.** Run the following on the Mac to start the helper at login. Replace `--enable-login` with `--login-status` to check it or `--disable-login` to undo it.

```sh
"$HOME/Applications/Extended Monitor Pointer.app/Contents/MacOS/MonitorPointer" --enable-login
```

**Omarchy launcher.** Close the manual viewer with <kbd>Esc</kbd>, then install the built receiver and user service from the project root on Omarchy.

```sh
dest="$HOME/.local/share/extended-monitor/native"
mkdir -p "$dest" ~/.config/systemd/user ~/.local/share/applications
install -m755 native/receiver "$dest/"
install -m644 native/launch.py native/monitor.py "$dest/"
install -m644 native/extended-monitor.service ~/.config/systemd/user/
install -m644 native/extended-monitor.desktop ~/.local/share/applications/
systemctl --user daemon-reload
```

Open **Extended Monitor** from the launcher. Opening it again restores full-screen on workspace 6. To disconnect, use <kbd>Esc</kbd> or `systemctl --user stop extended-monitor`.

**Direct scanout.** Launch with `python3 native/launch.py --direct-scanout` to temporarily enable Hyprland's global direct scanout setting if disabled. The launcher tries to restore it on exit. Local power and lock timers remain under your control.

</details>

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| The desktop stays narrow after opening it on an iPad. | Check that the Omarchy viewer is connected and running the updated launcher with [landscape lock](#landscape-lock) enabled. TailRemote must report a restorable display mode. |
| The pointer crosses the wrong edge. | Move **TailRemote Display** in macOS display settings to match the physical layout. |
| Pressing <kbd>C</kbd> makes no difference. | Check that **MonitorPointer** is running, that the Mac IP comes first in `peers`, and that the receiver can reach UDP `47371`. Look for `cursor=separate` or `Cursor separate` in the viewer output. |
| The cursor shape looks wrong. | Press <kbd>C</kbd> to use the embedded cursor. The helper relies on legacy macOS cursor APIs. Quit the helper before editing its configuration or rebuilding it. |
| The viewer won't start at 4K. | Try `python3 native/launch.py --profile 1` and check hardware decoding support. |
| A virtual display remains after disconnecting. | Check TailRemote on the Mac and remove the unused display. Avoid replacing it mid-session because TailRemote reuses the virtual display ID. |

<details>
<summary>Run the tests</summary>

On Omarchy, run the launcher tests and the local pointer protocol test.

```sh
python3 -B -m unittest discover -s tests
g++ -std=c++20 -Inative tests/pointer-loopback.cpp -o pointer-test -ldatachannel -lavutil -lavcodec
./pointer-test
```

On macOS, run the peer configuration and simulated startup tests.

```sh
clang -fobjc-arc -Wall -mmacosx-version-min=13.0 -Inative -framework AppKit -framework CoreGraphics -framework ServiceManagement tests/pointer-startup.m -o pointer-test
./pointer-test
```

</details>

## Credits and license

Thanks to [Lewis Orton](https://lewiso.com/about) for building [TailRemote](https://github.com/LewisOrton/tailremote). Its virtual display support made this project possible. You can [support his work here](https://buymeacoffee.com/lewisorton).

Extended Monitor for Omarchy is an unofficial companion released under the [GNU Affero General Public License v3](LICENSE).
