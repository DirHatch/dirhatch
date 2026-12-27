# Themes

A theme sets the colors of the main window: tabs, file panels, the
terminal, the viewer and editor, and the status bar. Menus, dialogs, scroll
bars, and the title bar keep the look of your operating system. They only
follow light or dark.

## Choose a theme

Everything is in **View → Theme**:

- **Match System**, **Light**, or **Dark**: Match System follows the
  operating system when it changes between light and dark.
- **Light Theme** and **Dark Theme**: the theme to use for each of them.

DirHatch comes with these themes:

- **DirHatch Light** and **DirHatch Dark**: the default.
- **Matrix**: dark, green text on black, like an old green terminal.
- **Swordfish**: dark, pale green and blue text on blue-black.
- **System Colors**: the colors and file icons of your operating system.

## Make your own theme

1. Choose the theme you want to start from.
2. Choose **View → Theme → Duplicate Current Theme…** and enter a name.
   DirHatch creates a theme file, switches to the new theme, and opens the
   themes folder in a panel.
3. Press `F4` on the file, change some colors, and save it with `F2`. The
   window changes as soon as you save.

If a file has a mistake, DirHatch shows what is wrong and the line number,
and keeps the last colors that worked. **View → Theme → Theme Problems…**
lists all mistakes. It is in the menu only when there are some.

To share a theme, send the file. To add a theme you got from somebody, put
the file into the themes folder. A theme file holds only colors: it cannot
run anything.

To remove a theme, delete its file.

## Import a theme from another program

Choose **View → Theme → Import Theme**, then the program, then the file.
DirHatch makes a theme from its colors and saves it in the themes folder. You
can change it like any other theme.

| Program | File |
| --- | --- |
| iTerm2 | `.itermcolors`. In iTerm2: Settings → Profiles → Colors → Color Presets → Export |
| Windows Terminal | `settings.json`, or a file with one color scheme |
| PuTTY | `.reg`. Export `HKEY_CURRENT_USER\Software\SimonTatham\PuTTY\Sessions` in the Registry Editor |
| GNOME Terminal | The output of `dconf dump /org/gnome/terminal/legacy/profiles:/ > profiles.txt` |
| Konsole | `.colorscheme` |
| Xfce Terminal | `.theme` |
| Alacritty | `.toml` |
| Kitty | `.conf` |
| Ghostty | A theme file or `config` |
| WezTerm | A color scheme in a `.toml` file, not `wezterm.lua` |
| xterm, urxvt | `.Xresources` or `.Xdefaults` |
| Total Commander | `wincmd.ini` |
| Far Manager | `.farconfig` |
| Double Commander | `colors.json` (version 1.1 or later) |
| Midnight Commander | A skin, `.ini` |

If a file has several themes, DirHatch asks which one you want.

- The colors of a terminal theme are used for the terminal, and for the
  background and text of the panels and the editor. DirHatch makes the other
  colors from them, and changes those that would be hard to read.
- A theme from a file manager sets the panels. The terminal gets the same
  background and text.
- Colors that a program only takes from the operating system are not in its
  file. DirHatch uses its own for them.

Themes belong to their authors. Before you share an imported theme, check
its license.

## The themes folder

**View → Theme → Show Themes Folder** opens it in a panel.

| System | Folder |
| --- | --- |
| macOS | `~/Library/Application Support/DirHatch/themes` |
| Windows | `%LOCALAPPDATA%\DirHatch\themes` |
| Linux | `~/.local/share/DirHatch/themes` |

Every file there that ends with `.json` is a theme.

## The theme file

```json
{
  "formatVersion": 1,
  "name": "My Theme",
  "appearance": "dark",
  "colors": {
    "panel.background": "#101418",
    "panel.cursor.background": "#7A4DD8"
  }
}
```

- `formatVersion`: always `1`.
- `name`: the name in the menu. Without it, the file name is used.
- `appearance`: `dark` or `light`. It decides if the theme is in the menu
  Dark Theme or Light Theme.
- `colors`: each color is `#` and six hex digits (red, green, blue). Colors
  that are not in the file come from DirHatch Dark or DirHatch Light, so a
  theme can be very short.

JSON has no comments, and the last line in a list has no comma at the end.

## Colors

### Window

| Name | Used for |
| --- | --- |
| `window.background` | Tab bar and status bar |
| `window.text` | Text on it |
| `window.mutedText` | Less important text: other tabs, status messages |
| `window.border` | Lines between the parts of the window |
| `window.accent` | Highlights: the "on" in "Panel sync: on", the cursor in the command line, key names in the editor |

### File panels

| Name | Used for |
| --- | --- |
| `panel.background` | Background of the file list |
| `panel.text` | File names |
| `panel.mutedText` | Sizes, dates, column titles |
| `panel.folderIcon`, `panel.fileIcon` | Icons |
| `panel.cursor.background`, `panel.cursor.text` | The row under the cursor in the active panel |
| `panel.cursor.inactiveBackground` | The same row in the other panel |
| `panel.marked.text` | Marked files and the stripe beside them, and "Modified" in the editor |
| `panel.marked.cursorStripe` | The stripe if the cursor is on a marked file |
| `pathBar.background`, `pathBar.text` | The path above a panel |
| `pathBar.host` | The server in the path |
| `pathBar.active.background`, `pathBar.active.text`, `pathBar.active.host` | The same for the active panel, and the header of the viewer and editor |
| `error.text` | Error messages, and a search that finds nothing |

### Work as root

| Name | Used for |
| --- | --- |
| `root.background`, `root.badgeText` | Red labels such as "Terminal: root" |
| `root.text` | Tab titles and other text about root |
| `root.pathBar.background` | The path above a panel that works as root |

These colors warn you, so they must stay easy to read. If a theme makes them
too hard to read, DirHatch changes them and tells you.

### Terminal

| Name | Used for |
| --- | --- |
| `terminal.background`, `terminal.text` | The terminal and the command line |
| `terminal.cursor` | The cursor in the terminal |
| `terminal.selection.background`, `terminal.selection.text` | Selected text |
| `terminal.ansi.black`, `red`, `green`, `yellow`, `blue`, `magenta`, `cyan`, `white` | The 8 standard colors programs use |
| `terminal.ansi.brightBlack`, `brightRed`, `brightGreen`, `brightYellow`, `brightBlue`, `brightMagenta`, `brightCyan`, `brightWhite` | The 8 bright colors |

The names in the last two rows all start with `terminal.ansi.`, for example
`terminal.ansi.brightRed`.

### Viewer and editor

| Name | Used for |
| --- | --- |
| `editor.background`, `editor.text` | The text |
| `editor.lineNumber.background`, `editor.lineNumber.text` | Line numbers |
| `editor.currentLine` | The line with the cursor |
| `editor.selection` | Background of selected text |
| `syntax.comment`, `syntax.string`, `syntax.number`, `syntax.keyword`, `syntax.type`, `syntax.preprocessor`, `syntax.variable`, `syntax.regex`, `syntax.error` | Code |
| `syntax.tag`, `syntax.attribute` | HTML and XML |
| `syntax.heading` | Headings in Markdown, sections in settings files |
| `syntax.added`, `syntax.deleted` | Lines in a diff |

For complete examples, see the themes that come with DirHatch:
[dirhatch-dark.json](../apps/desktop/themes/dirhatch-dark.json),
[dirhatch-light.json](../apps/desktop/themes/dirhatch-light.json),
[matrix.json](../apps/desktop/themes/matrix.json), and
[swordfish.json](../apps/desktop/themes/swordfish.json).
