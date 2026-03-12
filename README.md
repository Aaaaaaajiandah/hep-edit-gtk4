# hep-edit

A VSCode-style GUI editor built for the hep ecosystem. Dark theme, tabbed editing, file tree, syntax highlighting, integrated hep command panel, and a built-in terminal.

```
┌──────────────────────────────────────────────────────────────┐
│ File   hep   Help                                            │
├──────────────┬───────────────────────────────────────────────┤
│              │  [main.c ●] [forge.rs]                        │
│  EXPLORER    ├───────────────────────────────────────────────┤
│  ▼ src       │  fn main() {                                  │
│    main.c    │      let args = env::args()...                │
│    forge.rs  │                                               │
│  ▼ tests     ├───────────────────────────────────────────────┤
│    test.c    │  HEP  [status] [diff] [log] [stage] [commit]  │
│              │  $ hep light                                  │
│              │  M  src/main.c                                │
├──────────────┴───────────────────────────────────────────────┤
│  $ bash                                                      │
├──────────────────────────────────────────────────────────────┤
│  ⎇ main   M:1        c    Ln 42, Col 8                       │
└──────────────────────────────────────────────────────────────┘
```

## Install dependencies

```bash
# Debian / Ubuntu / Mint
sudo apt install libgtk-3-dev libvte-2.91-dev

# Fedora / RHEL
sudo dnf install gtk3-devel vte291-devel

# Arch
sudo pacman -S gtk3 vte3
```

## Build and run

```bash
make
./hep-edit                   # open current directory
./hep-edit /path/to/project  # open a specific folder
./hep-edit src/main.c        # open a file directly
```

## Install system-wide

```bash
sudo make install            # installs to /usr/local/bin/hep-edit
sudo make uninstall
```

## Features

**Editor**
- Tabbed editing — open as many files as you want
- Syntax highlighting for C, Rust, and Python (keywords, strings, comments, numbers, function calls)
- Unsaved changes indicator (● in tab title)
- Save As dialog for new files
- Line/column display in status bar

**File tree**
- Sidebar shows the full directory tree
- Double-click a file to open it in a new tab
- Dirs sort before files, hidden files excluded

**hep panel**
- Quick buttons: `status`, `diff`, `log`, `stage all`, `commit`, `push`
- Type any hep command directly in the entry box and press Enter
- Diff output is colour-coded (green additions, red deletions)
- Commit dialog prompts for a message, then runs `hep aaa && hep wave -m "..."`
- Status bar shows current branch (⎇) and modified file count

**hep menu**
- File → shortcuts for all common operations
- hep → status, diff, log, stage all, gpu (graph), bridge (export), hotel (stats)

**Terminal**
- Integrated VTE terminal at the bottom
- Starts a shell in your project directory
- Toggle with `Ctrl+Shift+~`

## Keyboard shortcuts

| shortcut | action |
|---|---|
| `Ctrl+N` | new file |
| `Ctrl+O` | open file |
| `Ctrl+S` | save |
| `Ctrl+W` | close tab |
| `Ctrl+Tab` | next tab |
| `Ctrl+Shift+~` | toggle terminal |

## Syntax highlighting

Highlighting is done with a hand-written tokenizer — no external library needed. Supported:

| language | extensions |
|---|---|
| C / C++ | `.c` `.h` `.cpp` `.hpp` |
| Rust | `.rs` |
| Python | `.py` |

Highlighting updates 300ms after you stop typing to keep the editor fast.

## Ecosystem

| tool | purpose |
|---|---|
| `hep` | version control (92 commands) |
| `hep-server` | repo hosting server |
| `hep-ci` | CI pipeline runner |
| `hep-forge` | PRs + issues + code review |
| `hep-registry` | package registry |
| `hep-deploy` | deployment manager |
| `hep-edit` | this |
