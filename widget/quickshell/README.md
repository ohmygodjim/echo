# Echo Plain Quickshell Widget

Standalone status widget for Echo that works in any Quickshell bar (CachyOS,
Hyprland, Arch, etc.) with zero Omarchy dependencies.

## Quick start (3 lines)

Copy `widget/core/` and `widget/quickshell/` into your Quickshell config, then:

```qml
import "path/to/widget/quickshell"

EchoBarItem {}
```

## Options

| Property | Default | Description |
| --- | --- | --- |
| `cliCommand` | `"echo-torrent"` | CLI binary to query (`status --json`, `pause`, `resume`, `open`). |
| `light` | `false` | Use the built-in light palette instead of dark. |
| `palette` | `null` | Override with a custom token map (`bg`, `text`, `muted`, `border`, `surfaceFaint`, `hoverBg`, `accent`, `error`, `warning`, `success`, `fontFamily`, `titleSize`, `bodySize`, `captionSize`, `radius`, `motionMs`). |
| `iconColor` | `#e6e6eb` / `#1f2328` | Bar glyph and speed label colour. |
| `iconSize` | `16` | Bar glyph size in pixels. |

Left-click toggles the popup; right-click opens Echo.
