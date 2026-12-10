# SSH Explorer

A Qt6 + libssh file explorer for Linux (also builds on Windows) that browses local
files and remote machines over SFTP. Remote hosts can be Linux or Windows
(Windows needs the built-in *OpenSSH Server* feature enabled).

## Saved hosts

Shown in the sidebar automatically:

- **SSH Config**: every `Host` in `~/.ssh/config` (follows `Include`, skips wildcards).
  Connecting uses the alias, so `HostName`, `User`, `Port`, `IdentityFile` and `ProxyJump` all apply.
- **Known Hosts**: unhashed entries in `~/.ssh/known_hosts` that aren't already in the config.
- **PuTTY** (Windows only): saved PuTTY SSH sessions from the registry.

"Connect to Server…" (Ctrl+K) can also append a new host to `~/.ssh/config`.

## Auth

ssh-agent → keys in `~/.ssh` / `IdentityFile` (it prompts for passphrases) → keyboard-interactive (2FA) → password.
Unknown host keys are shown with their SHA256 fingerprint and saved to `known_hosts`. A changed key is refused.

## Look

Settings (Ctrl+, or ≡ → Settings) has theme presets: Dark, Light, Midnight, Nord, Catppuccin Mocha, Gruvbox and Rosé Pine.
It also has an accent colour, window transparency, grid icon size (or Ctrl+scroll in the grid) and thumbnails.
For a frosted-glass look on Hyprland, set opacity below 100% and enable `decoration:blur`.
Turning transparency on needs one restart; after that, changes apply live. It uses its own icon set for the UI and your icon theme for file types.
The sidebar has Places, Remote (green dot = connected), Known Hosts, and Devices with storage bars.
The path bar is a breadcrumb: click a segment to jump there, or click empty space / press Ctrl+L to type a path.
There's a grid view with image thumbnails (local folders) and a list view (Ctrl+1 / Ctrl+2).

## Transfer speed

On Linux, macOS and BSD servers files are streamed through the SSH connection (`cat` for files,
one `tar` stream for folders) instead of one SFTP request per 32 KB chunk or per file. Big downloads
use 4 parallel streams.

| 30 ms round trip | before | now |
|---|---|---|
| upload 64 MB file | 0.5 MB/s | 54 MB/s |
| download 64 MB file | 18 MB/s | 53 MB/s |
| upload 2000 small files | 187 s | 0.4 s |
| download 2000 small files | 375 s | 0.9 s |

It switches itself off (back to SFTP) for Windows servers, SFTP-only accounts and shells that print
a login message. With libssh 0.11+ the SFTP fallback also pipelines reads and writes. AES-GCM is preferred
over ChaCha20 (faster with AES-NI), unless `Ciphers` is set in `~/.ssh/config`.
Toggle: Settings → Behaviour → Fast transfers.

## Clipboard, drag & drop

- Copy/cut/paste uses the system clipboard. Files copied or cut in Nautilus, Dolphin, Thunar or Nemo can be pasted into an SSH tab, and the other way round.
  A cut-paste moves the files (local originals go to the trash).
- Paste a screenshot or copied image and it's saved as "Pasted image <date>.png".
- Drag files between tabs (hover a tab to switch to it), onto folders, or out to other apps.
  Dragging within one place moves, between places copies. Hold Ctrl to force copy, Shift to force move.

## Sidebar: Pinned and Recent

- **Pinned:** right-click a folder or file → Pin to Sidebar (or Ctrl+D, or drag it onto the sidebar).
  Works for local, SSH and Windows-drive folders; SSH pins reconnect and jump straight to the folder.
  Right-click a pin to rename, reorder or unpin it.
- **Recent:** Modified Today and Modified Yesterday (searches your home folder) and Recently Installed
  (apps from the last 30 days, from the pacman log, Flatpak and ~/.local/share/applications). Double-click an app to launch it.

## Windows drives: built-in NTFS reader

SSH Explorer includes its own read-only NTFS implementation, so Windows partitions open even when the
ntfs3 kernel module or ntfs-3g doesn't work. It reads the raw partition through udisks2, so polkit asks for your password once.
It parses the MFT, directory B-trees, fragmented and sparse files, LZNT1-compressed files, junctions and symlinks.
EFS-encrypted and CompactOS (WOF) compressed files aren't supported. Copy files out to anywhere, including SSH servers.
Settings → Sidebar & Drives lets you switch to mounting with the kernel driver instead.

The Devices section lists mounted drives with usage bars, plus unmounted partitions such as your Windows drive.
Click one to mount it through udisks2 and open it, and use the eject button to unmount. Your polkit agent may ask for your password.
If Windows Fast Startup or hibernation has left NTFS locked, it offers a read-only mount and explains how to turn Fast Startup off.
EFI, Microsoft-reserved and recovery partitions are hidden, and btrfs subvolumes show as one "File System".

Needs `udisks2` (`sudo pacman -S --needed udisks2`) and a polkit agent (e.g. `hyprpolkitagent`).
With the kernel driver option, NTFS is mounted with `ntfs3` first, then falls back to ntfs-3g and finally offers the built-in reader.

## Features

- Tabs, one connection per host (shared between tabs for the same host)
- Back / forward / up / home, editable path bar, filter box, sorting with folders first
- Copy / cut / paste between any tabs: local↔remote, remote↔remote, server A→B
- Drag files from your desktop file manager into a tab to upload
- Open a remote file: it downloads to temp and opens in your default app. When you save it, the app asks to upload it back.
- Upload / download whole folders with progress and cancel
- Local deletes go to the trash. Remote deletes are permanent (it asks first).
- Open Terminal Here (F4): local shell, or `ssh -t host` straight into the remote folder
  (uses `$TERMINAL`, otherwise kitty / alacritty / foot / ghostty / wezterm / konsole / …)

## Build — CachyOS / Arch

```fish
sudo pacman -S --needed base-devel cmake qt6-base qt6-svg libssh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j(nproc)
./build/ssh-explorer
```

To install it into your app launcher:

```fish
sudo cmake --install build
```

## Share a single file for other distros (AppImage)

A binary built on CachyOS won't run on Ubuntu (its glibc and Qt are newer). Build an AppImage instead.
It bundles Qt and libssh and runs on Ubuntu 24.04+, Debian 13, Fedora 40+, Mint 22+ and Arch/CachyOS:

```fish
sudo pacman -S --needed podman
bash packaging/appimage-docker.sh      # builds inside an Ubuntu 24.04 container
```

This produces `SSH_Explorer-x86_64.AppImage`. On the other PC: `chmod +x SSH_Explorer-x86_64.AppImage` and run it.
Ubuntu needs `sudo apt install libfuse2t64` once to run AppImages, or start it with `--appimage-extract-and-run`.

Or push the project to GitHub: `.github/workflows/appimage.yml` builds the AppImage on every push
(download it from the run's Artifacts).

## Build — Ubuntu / Debian

```sh
sudo apt install build-essential cmake qt6-base-dev qt6-svg-dev libssh-dev
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
```

## Build — Windows

**Easiest: let GitHub build it.** Push the project to a GitHub repo. `.github/workflows/windows.yml` builds a
portable folder (`ssh-explorer.exe` + all DLLs) on every push. Download it from the run's *Artifacts*, unzip,
and double-click `ssh-explorer.exe`. Nothing needs to be installed on the Windows PC.

**Or build on Windows yourself:** install [MSYS2](https://www.msys2.org), open the *MSYS2 UCRT64* shell, then:

```sh
cd /c/path/to/ssh-explorer
bash packaging/build-windows.sh
```

That creates `dist/SSH-Explorer-windows.zip` with the same portable folder.

## Shortcuts

| Key | Action |
|---|---|
| Enter / double-click | Open |
| Backspace, Alt+Up | Up |
| Alt+Left / Alt+Right | Back / Forward |
| F5 | Refresh (or reconnect) |
| F2 | Rename |
| Delete | Trash (local) / delete (remote) |
| Ctrl+C / Ctrl+X / Ctrl+V | Copy / cut / paste |
| Ctrl+Shift+N | New folder |
| Ctrl+Shift+C | Copy path |
| Ctrl+L | Edit path |
| Ctrl+F | Filter |
| Ctrl+1 / Ctrl+2 | Grid / list view |
| Ctrl+H | Toggle hidden files |
| Ctrl+T / Ctrl+W | New / close tab |
| Ctrl+K | Connect to server |
| Ctrl+, | Settings |
| Ctrl+D | Pin to sidebar |
| Ctrl+Q | Quit |
| F4 | Terminal here |

## Layout

```
src/Backend.*        common interface + path helpers
src/LocalBackend.*   local filesystem
src/SftpBackend.*    libssh session, host-key check, auth, SFTP ops, shell streaming, async SFTP
src/TarStream.*      streaming tar writer/extractor for fast folder transfers
src/SshConfig.*      ~/.ssh/config, known_hosts, PuTTY discovery
src/ExplorerPane.*   one tab: listing, navigation, file operations, transfers
src/MainWindow.*     sidebar, tabs, global actions
src/Theme.*          palette, stylesheet, built-in SVG icons
src/Breadcrumb.*     clickable path bar
src/Settings.*       preferences (QSettings)
src/SettingsDialog.* settings window
src/Drives.*         lsblk/udisks2 drive listing, mount, unmount
src/NtfsBackend.*    built-in read-only NTFS reader (+ LZNT1 decompressor)
src/Recent.*         Modified Today/Yesterday, Recently Installed, .desktop launching
src/ConnectDialog.*  manual connection dialog
```
