# Third-party components

Components that are shipped with DirHatch, with their licenses. Build tools
that are not shipped are not listed.

When you add a dependency, add it here in the same pull request. Allowed
licenses: MIT, BSD, ISC, Apache 2.0, zlib, Boost, CC0, HPND (the short
permissive license of Scintilla), and MPL 2.0. LGPL is
allowed only for libraries that ship as replaceable shared libraries (Qt).
GPL, AGPL, and "source available" or non-commercial licenses are not allowed.

| Component | Used by | License | Notes |
|---|---|---|---|
| [Qt 6](https://www.qt.io/) (Core, Gui, Widgets, Protobuf, Core5Compat) | Desktop app | LGPL-3.0-only | Shipped as unmodified shared libraries. Source: https://download.qt.io/ |
| [libvterm](https://www.leonerd.org.uk/code/libvterm/) 0.3.3 | Desktop app (terminal) | MIT | Copied unchanged into `third_party/libvterm` |
| [Scintilla](https://www.scintilla.org/) 5.7.0 | Desktop app (viewer and editor) | HPND | Copied unchanged into `third_party/scintilla` |
| [Lexilla](https://www.scintilla.org/Lexilla.html) 5.6.0 | Desktop app (syntax colors) | HPND | Copied unchanged into `third_party/lexilla` |
| [Go Protocol Buffers](https://github.com/protocolbuffers/protobuf-go) | Core | BSD-3-Clause | |
| [go-pty](https://github.com/aymanbagabas/go-pty) | Core (terminal) | MIT | |
| [creack/pty](https://github.com/creack/pty) | Core (terminal, macOS and Linux) | MIT | |
| [u-root termios](https://github.com/u-root/u-root) | Core (terminal, macOS and Linux) | BSD-3-Clause | |
| [golang.org/x/sys](https://pkg.go.dev/golang.org/x/sys) | Core | BSD-3-Clause | |
| [golang.org/x/crypto](https://pkg.go.dev/golang.org/x/crypto) | Core (SSH, terminal) | BSD-3-Clause | |
| [golang.org/x/mod](https://pkg.go.dev/golang.org/x/mod) | Core (compares versions for the update check) | BSD-3-Clause | |
| [golang.org/x/text](https://pkg.go.dev/golang.org/x/text) | Core (text encodings for the editor) | BSD-3-Clause | |
| [pkg/sftp](https://github.com/pkg/sftp) | Core (servers) | BSD-2-Clause | |
| [kr/fs](https://github.com/kr/fs) | Core (servers, used by pkg/sftp) | BSD-3-Clause | |
| [kevinburke/ssh_config](https://github.com/kevinburke/ssh_config) | Core (servers) | MIT | |
| [Microsoft/go-winio](https://github.com/Microsoft/go-winio) | Core (SSH agent on Windows) | MIT | |
