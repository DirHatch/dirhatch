# Lexilla

Syntax-color lexers for Scintilla, used by the built-in viewer and editor
(ADR-0015).

- Upstream: https://www.scintilla.org/Lexilla.html
- Version: 5.6.0 (`lexilla560.tgz`,
  SHA-256 `25a093ead6b57eb0babbc0b6726e2b6919b1449441a86c476184ee1d24ecd730`)
- License: the same as Scintilla, see [License.txt](License.txt)

Only `include/`, `lexlib/`, `lexers/`, `src/Lexilla.cxx`, `License.txt`, and
`version.txt` from the release are kept. The files are unchanged; to update,
replace them with a newer release and update this file. The build is in
`third_party/CMakeLists.txt`.
