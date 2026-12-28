<a id="readme-top"></a>

<div align="center">

<img src="assets/rayomd.png" alt="RayoMD mascot" width="170">

# RayoMD GUI

**Markdown on the left; the PDF, the EPUB or the Word pages on the right, updated as you type.**<br>
A native desktop app for Omarchy, Wayland desktops and Windows. No browser. No Qt. No Electron.

<a href="https://github.com/Butterski/rayomd-gui/releases/latest"><img alt="Version: 2.1.0" src="https://img.shields.io/badge/version-2.1.0-informational?style=for-the-badge"></a>
<a href="LICENSE"><img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-blue.svg?style=for-the-badge"></a>
<a href="https://omarchy.org"><img alt="Made for Omarchy" src="https://img.shields.io/badge/made%20for-Omarchy-7aa2f7?style=for-the-badge"></a>

<a href="https://github.com/Butterski/rayomd-gui/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/Butterski/rayomd-gui/actions/workflows/ci.yml/badge.svg"></a>
<a href="https://github.com/Butterski/rayomd-gui/actions/workflows/release.yml"><img alt="Release" src="https://github.com/Butterski/rayomd-gui/actions/workflows/release.yml/badge.svg"></a>
<a href="https://github.com/Butterski/rayomd-gui/actions/workflows/codeql.yml"><img alt="CodeQL" src="https://github.com/Butterski/rayomd-gui/actions/workflows/codeql.yml/badge.svg"></a>
<img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white">
<img alt="Platforms: Linux (Wayland) and Windows" src="https://img.shields.io/badge/platform-Linux%20(Wayland)%20%7C%20Windows-2ea44f">

[**Download**](https://github.com/Butterski/rayomd-gui/releases/latest) ·
[Quick start](#quick-start) ·
[Features](#features) ·
[Performance](#performance) ·
[Building](#building)

<img src="assets/screenshot-math-toc.png" alt="RayoMD GUI: the Markdown source of tester.md on the left, its PDF with a table of contents, formulas and highlighted code in the middle, the switch between PDF, EPUB and DOCX above it, the export options on the right">

</div>

> [!TIP]
> **New in 2.1:** figures, tables and equations have names and [references](#editor-and-preview) that the
> editor completes and checks. Pages of PDF files stand in a document as pictures, and the preview draws
> them whatever program made them. Photos stand upright and can be [reduced](#export-options), a PDF can be
> PDF/UA-2, and emoji are in colour where you switch them on. The
> [Word page](#writing-on-the-word-page) leaves alone what stands around an edit. 2.0 brought the EPUB and
> Word views, writing on the Word page, and opening Word and EPUB files.

RayoMD GUI is the desktop app of [RayoMD](https://github.com/Butterski/rayomd): write Markdown and
see the PDF, the EPUB e-book or the Word document it becomes as you type, then export it. The Word
pages are an editor too: click on them and write, and the Markdown follows. Word and EPUB files open
the same way, as Markdown.

It runs on its own small toolkit, drawn by its own software renderer: on Linux the program needs only
the C library, on Windows only system DLLs. The previews are the exports themselves: what the engine
just built in memory, drawn by the app's own PDF renderer, EPUB reader and Word layout, not by a browser
or an office suite.

## Highlights

<table>
<tr>
<td width="33%" valign="top">

### Live
A keystroke reaches the PDF preview in about **2 ms** in `tester.md`, the EPUB and Word ones in
**1 ms**. No waiting timer, and a slow build never holds up typing.

</td>
<td width="33%" valign="top">

### Edit on the page
The Word view takes the caret: type, format, split and join paragraphs, lists and table cells where
you read them. One document, one undo history, two ways in.

</td>
<td width="33%" valign="top">

### Omarchy native
Follows the current **Omarchy** theme and font as they change, in the look of Omarchy's own
apps. 23 Omarchy themes are built in for other desktops.

</td>
</tr>
<tr>
<td valign="top">

### Small
A **3.0 MB** Linux download and a 3.7 MB Windows download, with the three viewers. No browser engine,
toolkit or runtime to install.

</td>
<td valign="top">

### Three formats, both ways
**PDF** (also PDF/A-3b, PDF/A-4, PDF/UA-1 and PDF/UA-2), **EPUB 3** and **DOCX**, with styles, themes,
contents and notes. Word and EPUB files open as Markdown, with their pictures.

</td>
<td valign="top">

### Hardened
Untrusted documents, images and fonts are read within work and memory limits; fuzzed, and built
with the platforms' exploit mitigations.

</td>
</tr>
</table>

## Quick start

Each version is built for Arch Linux, other Linux and Windows and published as a
[release](https://github.com/Butterski/rayomd-gui/releases/latest).

<details open>
<summary><b>Omarchy and Arch Linux</b>: the package</summary>

```sh
curl -LO https://github.com/Butterski/rayomd-gui/releases/download/v2.1.0/rayomd-gui-2.1.0-1-x86_64.pkg.tar.zst
sudo pacman -U rayomd-gui-2.1.0-1-x86_64.pkg.tar.zst
rayomd-gui notes.md
```

It installs the program, its menu entry and its icons.

</details>

<details>
<summary><b>Other Linux</b>: glibc 2.34 or newer and a Wayland desktop</summary>

```sh
curl -LO https://github.com/Butterski/rayomd-gui/releases/download/v2.1.0/rayomd-gui-2.1.0-linux-x64.tar.gz
tar -xzf rayomd-gui-2.1.0-linux-x64.tar.gz
./rayomd-gui-2.1.0-linux-x64/rayomd-gui notes.md
```

For the application menu, put the program on your `PATH` and copy its menu entry and icons:

```sh
install -Dm755 rayomd-gui-2.1.0-linux-x64/rayomd-gui ~/.local/bin/rayomd-gui
cp -r rayomd-gui-2.1.0-linux-x64/share/. ~/.local/share/
```

</details>

<details>
<summary><b>Windows</b>: <code>rayomd-gui.exe</code></summary>

Download `rayomd-gui-2.1.0-windows-x64.zip` from the
[release page](https://github.com/Butterski/rayomd-gui/releases/latest), unpack it and
start `rayomd-gui.exe`, or drop a Markdown file on it.

</details>

<details>
<summary><b>Build from source</b></summary>

GCC or Clang and CMake 3.21 or newer, x86-64. The engine is the `external/rayomd` submodule:

```sh
git clone --recursive https://github.com/Butterski/rayomd-gui.git && cd rayomd-gui
cmake --preset linux-release && cmake --build --preset linux-release
build/linux-release/src/rayomd-gui notes.md
```

Windows and the tests: [Building](#building).

</details>

| Package | Size, 2.1.0 | For |
|---|---:|---|
| `rayomd-gui-<version>-1-x86_64.pkg.tar.zst` | 3,103 KB | Omarchy and Arch Linux: `pacman -U` |
| `rayomd-gui-<version>-linux-x64.tar.gz` | 3,040 KB | Linux with glibc 2.34 or newer: the program, its menu entry and icons |
| `rayomd-gui-<version>-windows-x64.zip` | 3,682 KB | Windows x64: one `rayomd-gui.exe` |

<p align="right"><a href="#readme-top">back to top ↑</a></p>

## Features

### Editor and preview

The editor is on the left, the document on the right, as PDF, EPUB or DOCX: the switch above it
chooses, and Export writes what it shows. A change goes to the engine at the end of the frame that
made it, and what you type while a build runs goes into the next one.

- **PDF:** the file Export writes, **0.5/255** from poppler's rendering on average over 51 test pages.
  Pages that did not change keep their images, and a page with a large picture draws again in about
  2 ms. A page far taller than it is wide (a custom 210 × 5080 mm page, 14,400 points, the engine's
  tallest) is drawn in strips of 2,048 rows, only the ones in view and next to them: its top shows as
  fast as an A4 page does. A document with `marp: true` in its front matter is a slide deck, a page a slide.
  Pages of other programs' PDF files that a document shows are drawn too, with their fonts, pictures (JPEG 2000, JBIG2 and
  fax among them), gradients, patterns and masks: 0.5/255 from poppler on average over 453 such pages.
- **EPUB:** the chapters as an e-reader flows them, as wide as the pane allows up to a comfortable
  line; `Ctrl+wheel` changes the text's size. Links open with a click.
- **DOCX:** Word's pages, with its headers, footers, notes, lists, tables and formulas, laid out by
  Word's rules. In a comparison with LibreOffice, 15 test documents of up to 53 pages came out with the same
  number of pages and nearly all the same line breaks, most lines within half a point.

Persian, Arabic and Hebrew run from the right in all three, their letters joined; an EPUB written in them has its
lists, quotes and tables from there too. (The Markdown editor itself shows them letter by letter from the left.)

The two panes stay together. A click in the editor shows its line in the preview, marked for a
moment by a bar beside it, and a double click on a PDF or EPUB page puts the caret on the Markdown line
that made it; a Word page has the caret itself. With *Sync scrolling* (on by default, in the options' Interface section), scrolling
either pane brings the other to the same place.

The Markdown shows in the theme's colours as you type: headings, list, quote and table markers,
emphasis delimiters, code spans and fenced code (one colour, the fence's language named), links,
images and footnotes, formulas, HTML comments, the front matter, names of figures and the like with the
references to them and, with the Obsidian dialect, wiki links. The font, the characters and their cells stay as they are, and the selection keeps
its own colour. Only the lines in view are coloured, and an edit recolours what it changed: a
fence typed at the top of a document recolours the lines below it a slice of about 0.2 ms per
frame, plain until their colours are known. *Syntax colors*, in the options' Interface section,
turns them off.

*Color emoji*, in the same section and off by default, shows emoji in the colours of the system's
emoji font: in the editor, on the EPUB and Word pages and in the app's labels. A sequence, as a
family, a skin tone, a flag or a keycap, is one picture there, two letters wide in the editor, and
one step of the caret. The text is not changed, and neither is an export: a PDF has its own *Color
emoji*. It needs a font such as Noto Color Emoji (Windows has Segoe UI Emoji); without one the status
line says so, and emoji stay text.

Typing helps with the Markdown. Enter continues a list or a quote (`- `, `1. ` counting up,
`- [ ] `, `> `, at the same indentation) and Enter on an empty item ends it; Tab and Shift+Tab
indent and outdent a list item. `Ctrl+I`, or the footer's insert button, opens a list at the caret:
page break, table of contents, image or PDF file, table, a table or figure with a caption, reference, callout (with
GitHub's five types), Mermaid flowchart and sequence diagram, math block, named equation, code block, front matter and
rule, each on lines of its own with the caret where you type next. Typing ```` ``` ```` at the start of a line lists the fence languages
the PDF highlights (and `mermaid`, `math`), `> [!` the callout types and, with the Obsidian
dialect, `[[` the document's headings and the names of the notes in its vault (`![[` the note
names alone); type to filter, Enter or a click picks, Escape closes.

Figures, tables, equations, listings and sections with a name are numbered, and `@fig:rig` refers to one
([how they are written](https://github.com/Butterski/rayomd/blob/master/docs/development/native_crossref.md)). `@` and a letter
list the document's names with their captions, in a group (`[@fig:rig; @tbl:runs]`) too. For a new figure, table or
equation the insert list takes the caption and proposes names made of its words that nothing else has.
The status line names what is referred to and has no name, or has the same twice, and the editor
shows those in red.

<img src="assets/screenshot-references.png" alt="A report: a chart that is a page of another PDF file, a formula and a table, each with a name on the left and its number on the right, references to them in the text, and emoji in colour in the editor and on the page">

An image dropped on a saved document, or picked in the insert list (PNG, JPEG or SVG, at most 32 MB),
is copied into an `images` folder beside it, never over an existing file, and linked at the caret. So is
a **PDF**: its pages stand in the exported PDF as they are, text as text. One of up to ten pages is
linked whole (`![offer](images/offer.pdf#pages=1-)`), a longer one by its first page, and the status
line says so; `#page=3` or `#pages=2-5` choose others. EPUB and DOCX show the alt text of such a page.

Photos stand upright in every view and export, however the camera was held. Pictures and PDF files the
preview shows are followed on disk: a plot that a script draws again, or for the first time, shows within
two seconds while the window has the focus, else when it gets it. The status line counts the images that
could not be shown, and says of a page of a PDF file why.

<img src="assets/screenshot-epub.png" alt="The EPUB view: a note with a list, a tip, a table and a formula, its Markdown on the left, the e-book's chapter on the right">

| Keys | Action |
|---|---|
| `Ctrl+O` / `Ctrl+N` | Open / new document |
| `Ctrl+S` / `Ctrl+Shift+S` | Save / save as |
| `Ctrl+E` / `Ctrl+Shift+E` | Export (PDF, EPUB or DOCX, whichever is shown) / export to another file |
| `Ctrl+,` | Show or hide the options |
| `Ctrl+I` | Insert a page break, image or PDF file, table, figure, reference, callout, diagram, math, code, front matter… at the caret |
| `Enter` / `Shift+Enter` | New line, continuing a list or quote / plain new line |
| `Tab` / `Shift+Tab` | Indent / outdent a list item (elsewhere `Tab` inserts a tab) |
| `Up`, `Down`, `Enter`, `Esc` | Move in, pick from, close the list at the caret |
| `Ctrl+=`, `Ctrl+-`, `Ctrl+0` | Editor text size up, down, back (`Ctrl+0` also resets the preview zoom) |
| `Ctrl+wheel` | Zoom the preview |
| Double click on a PDF or EPUB page | Put the editor's caret on the line it shows |
| `Ctrl+Q` | Quit |

Every action that would lose unsaved text asks first. Files dropped on the window open: `.md`,
`.markdown`, `.txt`, `.docx`, `.epub` and a reversible RayoMD PDF, one exported with its Markdown
source embedded, which opens as that source, checked byte for byte. `.png`, `.jpg`, `.jpeg`, `.svg` and
any other `.pdf` go into the document's `images` folder (save a new document first).

The open file is followed on disk, so an agent or another editor can write it while you watch
the preview: within a second of a change (a rewrite, or a new file renamed over it), focused or
not, a document without unsaved edits reloads, the caret on its text and the preview built again;
`Ctrl+Z` brings back the text before the reload. A document with unsaved edits is never replaced:
the status line says the file changed on disk, as it says when the file is deleted.

### Writing on the Word page

<img src="assets/screenshot-docx.png" alt="The DOCX view being edited: a selected word on the page, the paragraph style list and the formatting tools above it, the same words selected in the Markdown on the left">

With DOCX chosen, click on the page and write. What you type is what shows: a `*`, a `#` or a `<` stays
that character, escaped in the Markdown only where it would be read as syntax. Everything else is an
edit of the Markdown as well, as small as it can be, in the same undo history as the editor's.

- **Paragraphs:** Enter splits them and Backspace joins them. Enter also continues lists and quotes,
  renumbers the items after it, and on an empty item ends the list. `Shift+Enter` breaks the line. In a
  table, `Tab` goes to the next cell and, past the last one, adds a row.
- **Blocks as you type them:** `# `, `- `, `1. `, `> ` and `[ ] ` at the start of a paragraph become
  what they mean in Markdown, `---` and ```` ``` ```` with Enter too.
- **Formatting:** the tools above the page and their keys: paragraph style, bold, italic, underline,
  strikethrough, code, links, bulleted, numbered and task lists. They work from the Markdown side as
  well, on what is selected there.
- **Selections** are the same on both sides. Copied text goes to other programs as plain text and, pasted
  on the page, keeps its styles, links and lists; text from elsewhere is read as Markdown.
- **Captions and references:** the words of a caption are edited on the page, its number is not text. A reference
  is one thing to delete, copy and move, and what is typed beside it stays beside it.
- A click on a task's box ticks it. A double click on a formula or a picture shows it in the Markdown,
  where it is written. `Ctrl` and a click follow a link.

| Keys on the page | Action |
|---|---|
| `Ctrl+B`, `Ctrl+I`, `Ctrl+U` | Bold, italic, underline |
| `Ctrl+K` | Link: its address, empty to remove it |
| `Ctrl+1` … `Ctrl+6` | Heading of that level, again for a paragraph |
| `Ctrl+Shift+7`, `8`, `9` | Numbered, bulleted, task list |
| `Tab` / `Shift+Tab` | Next / previous cell; list item in / out |
| `Ctrl+Z`, `Ctrl+Y` | Undo, redo, in both panes |

### Opening Word and EPUB files

A `.docx` or `.epub` opens as a new Markdown document shown in its own format: headings, lists with
their numbers, tasks, quotes, tables, code, links, footnotes, formulas (Office Math and MathML as TeX)
and pictures. `Ctrl+S` saves the Markdown, by default beside the original, and copies the pictures into
`images` there, never over a file that is another's; `Ctrl+E` exports it as DOCX, EPUB or PDF again. The
original changes only if you export over it.

Markdown holds what a document says, not all of how it looks: fonts, colours, exact spacing, headers and
footers, comments and tracked changes stay behind.

### Export options

The engine's export options, in the panel on the right (`Ctrl+,`), those of the format shown:

<img src="assets/screenshot-options.png" alt="The options panel beside a PDF in a light theme: Markdown dialect, style, margins, page size, footnotes, theme file, contents, page breaks, code colours, diagrams, colour emoji, photos, PDF/UA, PDF/A">

- **Document:** the Markdown dialect (GitHub's, or Obsidian's: callouts with titles,
  `==highlights==`, `%%comments%%`, `[[wiki links]]` and `![[images]]`), style (Elegant, Modern,
  Tech), margins (also custom), page size (A4, A3, A5, Letter, Legal or custom, in landscape too)
  and a PDF theme file: company fonts, colours, header, footer and cover page.
- **Embedded notes** (Obsidian): `![[Note]]` alone on a line prints the note (*Embeds: Content*)
  or stays a link (*Link*); the preview builds again when an embedded note changes on disk.
- **Vault:** the folder embedded and linked notes are found in, by path or by name; by default
  the document's folder.
- **Hide #tags** (Obsidian): the note's `#tags` are left out of the PDF.
- **Auto height:** with a custom page size, one long page as tall as its content, for screens.
- **Footnotes:** at the end of the document, or at the foot of the page of their reference.
- **Contents:** a table of contents with its depth, headings numbered 1, 1.1, 1.1.1 to a depth,
  a new page before each heading of the top levels, page numbers, code coloured as on GitHub, and
  ` ```mermaid ` blocks drawn as diagrams (fifteen of Mermaid's types, from flowcharts to git
  graphs).
- **Color emoji** (PDF only, off by default): emoji as pictures from the system's emoji font, such as
  Noto Color Emoji; without one the status line says what to install.
- **Photos:** as their files are, or reduced to 96, 150, 220 or 300 pixels an inch of their place on the
  page, in every format. The preview shows them as they are.
- **Output:** PDF/A-3b, PDF/UA-1 or PDF/UA-2 (then PDF/A-4), compression, faster image encoding and the Markdown source embedded
  (PDF only), a PDF theme's font files embedded (EPUB whole, DOCX its TrueType faces; many font
  licences forbid it), URL images (Windows), opening the file after export. An EPUB is the document as
  chapters, split at page breaks; a DOCX is a Word document in Word's styles, with Word's lists, notes,
  table of contents and equations.
- **Black text for printing:** text, links and code in black, fills and diagrams in light greys,
  for a black-and-white printer; images keep their colours.
- **Linked notes:** the export is a book of the note and the notes it links to, 1 to 3 links
  deep; the status line says how many notes it added and how many it left out.
- **Backlinks:** with linked notes, each note of the book ends with the notes that link to it.

The options are remembered, with the window's size and the editor's text size.

### Themes

On Omarchy, *Follow Omarchy* takes the current theme's colours, its `shell.toml` sizes and the
Omarchy font, and follows a theme switch as it happens. Elsewhere *Automatic* follows the
system's light or dark mode (Tokyo Night or Catppuccin Latte), or you pick one of the 23 Omarchy
themes: Catppuccin, Catppuccin Latte, Ethereal, Everforest, Flexoki Light, Gruvbox, Hackerman,
Kanagawa, Last Horizon, Lumon, Lupine, Matte Black, Miasma, Nord, Osaka Jade, Retro 82, Ristretto,
Rose Pine, Solitude, Starship, Tokyo Night, Vantablack and White.

### Desktop integration

System file dialogs (the desktop portal on Linux, the common dialogs on Windows), the clipboard,
input methods such as fcitx5, Compose keys, fractional scaling and server-side decorations where
the compositor offers them. Saves replace the file atomically and keep its permissions. On Linux,
if the compositor goes away, unsaved text is written to a recovery copy first.

`rayomd-gui --snapshot out.png notes.md` writes the first complete frame to a PNG and prints
where startup's time went; the end-to-end tests run it on headless compositors.

<p align="right"><a href="#readme-top">back to top ↑</a></p>

## Performance

Measured on 2026-10-20 on Linux with an AMD Ryzen 5 PRO 4650GE in an Arch Linux container, pinned
to six cores, on headless Wayland compositors (medians of three runs; the keystroke rows with the
engine's incremental preview builds, `TinyPdf::BuildSession`, before: 1.3.4 in the same test;
the editor rows with syntax colours, medians of 12 runs, 1.3.4 in the same runs), and on Windows
on GitHub's runners (the CI runs of 2026-10-19 and 2026-10-20).

| Measure | Result |
|---|---:|
| Keystroke to the edited page's preview, `tester.md` (5 KB, 5 pages), median / p99 | **1.7 / 2.7 ms** (before 2.6 / 3.2) |
| The same, 8 copies (42 KB, 40 pages) | 1.9 / 2.8 ms (3.2 / 3.8) |
| The same, 70 copies (364 KB, 350 pages) | 3.7 / 5.3 ms (9.3 / 11.0) |
| The same, 700 copies (3.6 MB, 3,500 pages; the build worker's part is 17 ms; p99 is the first keystroke after a whole build) | 19 / 40 ms (75 / 102) |
| Keystroke to the EPUB / DOCX preview, typed in the editor, `tester.md`, median / p99 (2026-12-28) | **0.6 / 1.1 ms**, **0.7 / 1.1 ms** |
| The same, 8 copies; 70 copies (364 KB, 281 Word pages); 700 copies (2,801 pages), medians | 1.3, 1.2 ms; 6.8, 6.4 ms; 68, 56 ms |
| Keystroke on the Word page to the page, the same documents, medians | 0.7 ms; 1.4 ms; 6.4 ms; 55 ms |
| One keystroke in a 1 MiB document, editor and drawing, median / p99 | 0.15 / 0.20 ms (1.3.4: 0.17 / 0.20) |
| A frame while the preview / the editor scrolls, 1788×1097 window, 40 pages, median / p99 | 3.1 / 4.0 ms, 3.1 / 3.8 ms (1.3.4: 3.0 / 3.8, 3.1 / 3.7) |
| The same while an EPUB / a Word document scrolls (2026-12-21) | 2.3 / 3.1 ms, 2.2 / 2.8 ms (the PDF in that run: 2.1 / 3.1) |
| Syntax colours of a 10 MiB document (363,111 lines): its first scan, or after a fence typed at its top | 85 frames of at most 0.18 ms, 15 ms in all |
| Syntax colours' memory and size | 2 bytes a line (0.8 MiB for 10 MiB) and the lines in view; 48 KB of program |
| 2,021 emoji in colour, none shown before, in one 1920×1080 window: until all are drawn; a frame meanwhile, median / largest (2026-12-26, a font of pictures, of layers, of paint graphs) | 210, 66, 145 ms; 0.5 / 0.9 ms |
| Frames on Windows runners | one at each refresh of their 64 Hz display (15.6 ms apart) |
| Page 1 of `tester.md` at 1,200 px, first time / with warm caches | 6.5 / 1.1 ms |
| A 210 × 5080 mm page at 1,200 px (29,042 rows, 15 strips), its first strip / an A4 page whole, new preview thread / all 15 strips | 3.0 / 1.3 / 38 ms |
| Start to first frame / to the preview of `tester.md`, Linux (Weston, Sway) | 10–12 / 30–38 ms |
| The same on Windows runners | 14–29 / 67–161 ms (once 303 ms) |

A keystroke used to wait 80 ms for typing to pause (84 ms in `tester.md`); a build that is no
longer wanted is now abandoned, so quitting during the 3.6 MB build takes 25 ms. On Windows,
animated scrolling used to wait on a 16 ms timer, which the system clock's 15.6 ms ticks turn
into 31 ms; frames now come at each refresh of the display. A keystroke is quicker with syntax
colours than without them in 1.3.4: each colour's glyphs cover only their own tiles of the
compositor, where a row's text used to span the pane. The tests `bench.preview_latency`,
`bench.flow_latency` (EPUB and DOCX), `bench.typing`, `bench.scroll`, `bench.highlight` and `bench.emoji` print these numbers (`RGUI_SYNTAX_COLORS=0`
runs the first three without syntax colours; `RAYOMD_EMOJI_FONT` names the last one's font), `pdf.golden` and `pdf.preview_strips` the page
renders', `win32.frame_pacer` the Windows frame rate; `--snapshot` prints the startup ones.

## Boundaries

> [!NOTE]
> The PDFs are RayoMD's: its fast Markdown subset, not Pandoc's. What the engine does and does
> not render is in its [README](https://github.com/Butterski/rayomd#features) and
> [Native Markdown Support](https://github.com/Butterski/rayomd/wiki/Native-Markdown-Support).

- The Word view shows the pages Word makes of the DOCX when the document's fonts are installed; without
  them their stand-ins may break lines elsewhere. It is for RayoMD's documents and what opens as
  Markdown: Word's own drawings, charts and fields show as their results or not at all.
- The EPUB view reads the CSS that e-books use for text, tables and pictures; scripts, audio, video and
  fixed-layout books are not shown.
- The editor colours a Markdown subset, its rules in `src/ui/markdownhighlight.h`: inline syntax
  never spans lines, indented code and HTML blocks are not recognised, and fenced code takes one
  colour, not its language's.
- Linux needs a Wayland desktop; there is no X11 backend. x86-64 only.
- URL images are fetched on Windows only: the Linux program links no libcurl, so they show their
  alt text there.
- The interface font is the system's: Omarchy's monospace font on Linux, Cascadia Mono or
  Consolas on Windows.

<p align="right"><a href="#readme-top">back to top ↑</a></p>

## Building

The engine is the `external/rayomd` submodule; clone with `--recursive`, or run
`git submodule update --init` after cloning. Engine changes go to the `rayomd` repository
first; the submodule then moves to that commit.

On Linux (GCC or Clang, CMake 3.21 or newer):

```sh
cmake --preset linux-release && cmake --build --preset linux-release && ctest --preset linux-release
```

On Windows, in an MSYS2 UCRT64 shell:

```sh
cmake --preset windows-mingw && cmake --build --preset windows-mingw
build/windows/tests/rayomd-gui-tests.exe
```

`-DRAYOMD_EMOJI=OFF` builds the app without emoji in colour and without its two switches, 80 KB smaller.

`tests/e2e/run_compositor.sh weston|sway` runs the app on a headless compositor and checks its
snapshot; ctest runs both when weston and sway are installed. On Arch, `linux/pkgbuild` builds a
package of the working tree: `cd linux/pkgbuild && makepkg -f`.

A push to `main` that changes `VERSION` runs the Release workflow
(`.github/workflows/release.yml`), as in RayoMD. It builds the Linux binary on Ubuntu 22.04 (so
it runs on glibc 2.34 or newer), the Arch package and the Windows executable, and publishes them
as the release `v<VERSION>`, tagged at that commit. A tag `v<VERSION>` or a manual run of the
workflow publishes the same; other pushes publish nothing (CI builds and tests them).

## Contributing

Read [`AGENTS.md`](AGENTS.md) first: the toolkit's conventions, the rule that the Linux program
needs nothing beyond the C library, the limits every reader of outside data keeps, and how to
build, test and fuzz.

## License

Apache License 2.0; see [`LICENSE`](LICENSE). [`NOTICE`](NOTICE) lists the third-party
material, among it the Omarchy theme palettes and icon paths (MIT, `third_party/omarchy/`).

<p align="right"><a href="#readme-top">back to top ↑</a></p>
