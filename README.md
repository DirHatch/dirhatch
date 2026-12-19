# DirHatch

[![CI](https://github.com/DirHatch/dirhatch/actions/workflows/ci.yml/badge.svg)](https://github.com/DirHatch/dirhatch/actions/workflows/ci.yml)
[![Security](https://github.com/DirHatch/dirhatch/actions/workflows/security.yml/badge.svg)](https://github.com/DirHatch/dirhatch/actions/workflows/security.yml)
<!-- Scorecard works only for public repositories. Uncomment after the repository is public:
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/DirHatch/dirhatch/badge)](https://scorecard.dev/viewer/?uri=github.com/DirHatch/dirhatch)
-->
[![License: MPL 2.0](https://img.shields.io/badge/license-MPL%202.0-blue)](LICENSE)
![Platforms](https://img.shields.io/badge/platform-macOS%20%7C%20Windows%20%7C%20Linux-lightgrey)
![Qt 6](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)
![Go](https://img.shields.io/badge/Go-00ADD8?logo=go&logoColor=white)
![Status: pre-alpha](https://img.shields.io/badge/status-pre--alpha-orange)

DirHatch is a fast, native, dual-pane file manager for software developers,
DevOps engineers, and system administrators. It aims to be a modern
alternative to Midnight Commander:

- two file panels, each showing a local or remote folder;
- SSH and SFTP with your existing `~/.ssh` setup;
- copying between local and remote machines and between servers;
- a built-in local and remote terminal that stays in sync with the panels;
- a built-in viewer and editor with syntax colors, for local and remote files;
- keyboard-first, with Midnight Commander-style shortcuts.

DirHatch runs on macOS, Windows, and Linux. It is built with Qt 6 (C++) for
the user interface and Go for the core. It does not use Electron.

## Status

Early development. There is no usable release yet. See the
[roadmap](docs/roadmap.md) for planned features.

## Building

See [CONTRIBUTING.md](CONTRIBUTING.md) for the tools you need and the build
steps for each system. In short:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

[ARCHITECTURE.md](ARCHITECTURE.md) explains how the parts fit together.

## Sponsors

DirHatch is free and open source. Sponsors help pay for code signing,
test servers, CI, and development time. A sponsorship supports the project
as a whole. It does not buy a specific feature or change the roadmap.

<!-- Enable when the GitHub Sponsors listing is public:
[Become a sponsor](https://github.com/sponsors/DirHatch)
-->

### Lead company sponsors

No lead company sponsors yet.

### Company sponsors

No company sponsors yet.

### Supporters

No supporters yet.

## License

DirHatch is licensed under the [Mozilla Public License 2.0](LICENSE).
Third-party components and their licenses are listed in
[THIRD_PARTY.md](THIRD_PARTY.md).
