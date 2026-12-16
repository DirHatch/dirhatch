# DirHatch

DirHatch is a fast, native, dual-pane file manager for software developers,
DevOps engineers, and system administrators. It aims to be a modern
alternative to Midnight Commander:

- two file panels with tabs, each showing a local or remote folder;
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

## License

DirHatch is licensed under the [Mozilla Public License 2.0](LICENSE).
Third-party components and their licenses are listed in
[THIRD_PARTY.md](THIRD_PARTY.md).
