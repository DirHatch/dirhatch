# Third-party components

Components that are shipped with DirHatch, with their licenses. Build tools
that are not shipped are not listed.

When you add a dependency, add it here in the same pull request. Allowed
licenses: MIT, BSD, ISC, Apache 2.0, zlib, Boost, CC0, and MPL 2.0. LGPL is
allowed only for libraries that ship as replaceable shared libraries (Qt).
GPL, AGPL, and "source available" or non-commercial licenses are not allowed.

| Component | Used by | License | Notes |
|---|---|---|---|
| [Qt 6](https://www.qt.io/) (Core, Gui, Widgets, Protobuf) | Desktop app | LGPL-3.0-only | Shipped as unmodified shared libraries. Source: https://download.qt.io/ |
| [Go Protocol Buffers](https://github.com/protocolbuffers/protobuf-go) | Core | BSD-3-Clause | |
