# Roadmap

This page lists the features we plan for DirHatch and the order in which we
plan to build them. It has no dates. Plans can change: features may move
between versions, and new ones may be added.

Some features are built into the app. Others are plugins: separate,
optional packages that use the public plugin API. The plugin API grows step
by step, so the order of the versions follows what each feature needs:

1. **File sources and actions:** show a new kind of storage in a panel, and
   add commands to menus. Needed from 2.0.
2. **Terminal providers:** open a shell that is not SSH, for example inside
   a container. Needed from 3.0.
3. **Rich views:** tables, trees, and live logs drawn by DirHatch for a
   plugin. Needed from 4.0.

## 1.0 — Foundation

Built in.

- **File manager:** two panels, local and remote folders, Midnight
  Commander-style shortcuts, bookmarks.
- **Panel tabs:** several folders open in each panel, local or remote.
- **SSH and SFTP:** your existing `~/.ssh` setup, keys, and SSH agent;
  copying between local and remote machines and between servers; a
  transfer queue.
- **Terminal:** local and remote terminals that stay in sync with the
  panels, including root mode after `sudo`.
- **Viewer and editor:** syntax colors, for local and remote files.
- **Plugin system:** the plugin API and `plugin-sdk/`, so that all later
  plugins can be built on it.

## 1.x — Power tools

Built in.

- **Archives as folders:** open zip, tar, gz, and 7z files in a panel and
  copy files in and out.
- **Compare and sync folders:** compare two panels (local or remote), sync
  the differences, and compare two files side by side.
- **Search:** find files by name and content. On servers, the search runs
  on the server.
- **SSH tunnels:** create and manage port forwarding.
- **Git in panels:** show the branch and the status of each file.

## 2.0 — Storage

Plugins.

- **WebDAV,** including Nextcloud.
- **S3** and S3-compatible storage, such as MinIO, Cloudflare R2, and
  Wasabi.
- **FTP and FTPS.**
- **SMB, Azure Blob Storage, and Google Cloud Storage.**

## 3.0 — Containers

Plugins.

- **Docker:** browse and copy container files in a panel; start, stop, and
  restart containers; logs; a shell in a terminal tab; Docker Compose
  projects.
- **Podman:** the same features as Docker.
- **Kubernetes:** pods as folders, logs, a shell in a pod, port forwarding,
  and editing resource YAML.

## 4.0 — Data

Plugins.

- **Database manager:** PostgreSQL, MySQL, and SQLite. Browse tables, run
  queries, and edit rows. Connect directly or through an SSH tunnel.
- **Redis browser:** browse and edit keys.

## Later

Ideas we want to build after 4.0. They are not planned for a version yet.

- **Server tools:** a process monitor, a log viewer (`tail -f`,
  `journalctl`), and systemd service control.
- **Password managers:** 1Password, Bitwarden, and KeePassXC.
- **Cloud SSH:** AWS Systems Manager and Google Cloud IAP.
- **User scripts:** your own commands, and a command palette to find and
  run them.
- **Team features:** shared connections and settings sync.
