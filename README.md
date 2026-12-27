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
[![Status: alpha](https://img.shields.io/badge/status-alpha-orange)](https://github.com/DirHatch/dirhatch/releases/tag/v0.2.0-alpha.1)

DirHatch is a native, dual-pane file manager for macOS, Windows, and Linux.
It combines Midnight Commander-style keyboard shortcuts with a built-in
terminal for local and remote work.

Open a local folder on the left and an SSH server on the right. Press
`Tab` to switch panels. The terminal switches between your local shell
and the server's shell, keeping both sessions open.

![DirHatch showing a local build folder on the left and the remote user's home folder on the right](docs/images/local-and-remote.png)

## Download

**[Download DirHatch 0.2.0-alpha.1](https://github.com/DirHatch/dirhatch/releases/tag/v0.2.0-alpha.1)**
for macOS (Universal), Windows (x64), or Linux (x86_64).
The release notes cover installation warnings and known limitations.

> [!WARNING]
> This first alpha is for testing only. Use test files and avoid production
> servers. Deleting files on a remote server or in root mode is permanent.

[Report a bug or suggest a feature](https://github.com/DirHatch/dirhatch/issues)
or see the [roadmap](docs/roadmap.md).

## Features

- Connect over SSH and SFTP using your existing `~/.ssh` configuration.
- Copy files between your computer and a server or directly between servers.
- Keep the active panel and terminal in the same folder with supported shells.
- View (`F3`) and edit (`F4`) local and remote files with syntax highlighting.
- Organize connections and folders across tabs and windows.
- Use the keys you already know: F-keys from Midnight Commander and Total
  Commander, and the usual Finder, Explorer, and text editor shortcuts.
  Every command is in the menus with its keys.
- Choose a light or dark theme, or [make your own](docs/themes.md).

<details>
<summary>More screenshots: SSH, file transfers, and root mode</summary>

**Connect to an SSH server**

![Connect to Server dialog with an SSH destination](docs/images/connect-to-server.png)

**Browse local and remote builds side by side**

![Local build folder beside a versioned build folder on the server](docs/images/build-folders.png)

**Copy selected files to the server**

![Copy dialog showing the remote destination for three selected files](docs/images/copy-to-server.png)

**Check a service and switch to root in the remote terminal**

![Expanded terminal showing the SSH service status and a root shell after sudo -s](docs/images/remote-terminal.png)

**See when a panel is running as root**

![Remote panel open at /root with red root indicators in the panel header and status bar](docs/images/root-panel.png)

</details>

## Building

DirHatch uses Qt 6 (C++) for the user interface and Go for the core.
It does not use Electron.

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
