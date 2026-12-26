# Changes

## 0.1.3

First public release, built for one setup.

What Echo does:

- A torrent app and bar widget for Omarchy, with its own build of Transmission's
  engine, which the kernel holds to the VPN, twice over: by systemd and by an
  nftables table of its own, so that neither a reload nor a stopping engine lets
  anything out beside the tunnel.
- Finished films are named "Title (year) (2160p) (DV)" and keep seeding; when
  unsure Echo asks first, and every rename can be undone. Move to Movies files a
  film into your library.
- Safe eject for the drive, and on exFAT the space for a file is written out
  before the download starts.
- Updates only when you ask, for Echo (from signed releases) and for the engine.
- The Connect button runs a command you set yourself (`vpnConnectCommand` in
  `echo-torrent.json`); Echo sets up no VPN.
- The programs, folders and units are named `echo-torrent`, the bar widget
  `echotorrent.bar`. Nothing moves a development version's files across.

Fixed since the earlier development versions:

- A magnet or torrent file opened while the engine was off is now handed to it
  as soon as it is up, with the window closed. One the engine refuses is shown
  with the reason and not tried again.
- A release named all in small letters gets proper capitals. Names that already
  have capitals are left as they are.
- A film moved to Movies shows its new name, and trashing it no longer leaves
  the empty folder Echo made for it.
- The list no longer goes blank while drive space is prepared.
- Long film names can be read in full in the details panel.
- The settings button in a narrow window is an icon in your theme's colour.
- The drive warning is readable on light themes, and the update list links to
  release notes.
- Names with invisible or direction-changing characters are refused.

Known limits in 0.1.3:

- Tied to one Surfshark WireGuard setup (`surfshark0`); support for any VPN is planned for 1.0.
- Programs with admin rights (`root` / `CAP_NET_ADMIN`) are out of scope for the VPN lock.
- Automatic recovery after sleep (suspend/resume) is not confirmed yet.
- English only.
