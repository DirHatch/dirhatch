# Scintilla

Editing component used by the built-in viewer and editor (ADR-0015), with
its Qt port (`ScintillaEditBase`).

- Upstream: https://www.scintilla.org/
- Version: 5.7.0 (`scintilla570.tgz`,
  SHA-256 `cc9a20bb7ce9fdd8f4ef32a7ba69fa252fcab47f80a149acaa4f5dd597ea1d01`)
- License: HPND-style permissive license, see [License.txt](License.txt)

Only `include/`, `src/`, the sources in `qt/ScintillaEditBase/`, `License.txt`, and
`version.txt` from the release are kept. The files are unchanged; to update,
replace them with a newer release and update this file. The build is in
`third_party/CMakeLists.txt` (upstream has only a qmake project for Qt). The
Qt port needs the Qt Core5Compat module.
