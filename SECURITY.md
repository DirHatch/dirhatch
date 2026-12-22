# Security policy

DirHatch works with your servers, SSH keys, and sometimes root rights, so we
take security problems seriously. Thank you for helping to find them.

## Reporting a vulnerability

Please **do not open a public issue or pull request** for a security problem.
Use GitHub's private form instead:

**[Report a vulnerability](https://github.com/DirHatch/dirhatch/security/advisories/new)**

Please include:

- what an attacker can do, and what they need for it (for example, a server
  the user connects to, or a file the user opens);
- the steps to reproduce it, with a small example if you can;
- your system, shell, and DirHatch version or commit.

We will confirm that we got your report, tell you what we find, and agree
with you on when to publish the details. If you like, we will name you in the
advisory.

## Supported versions

There is no release yet. Security fixes go to the `main` branch. After the
first release, fixes will go to the newest version.

## What DirHatch protects

We treat the following as untrusted. If any of it can run commands, read or
write files outside the folder the user chose, or get a secret, that is a
vulnerability:

- servers: their file names, file contents, links, and messages;
- names and contents of local files, for example from an archive;
- text printed in the terminal, including escape sequences;
- pasted text.

These promises are part of the design
([ARCHITECTURE.md](ARCHITECTURE.md) has the details):

- **Passwords and passphrases** are never written to disk or to logs.
- **Host keys** are checked against your `known_hosts`. If a server's key has
  changed, DirHatch does not connect with the new key as it is. It shows the
  old and new fingerprints and asks whether to replace the key; the default
  answer is no. Only "Replace Key" removes the old key from your
  `known_hosts` (the old file is kept as `known_hosts.old`). With
  `StrictHostKeyChecking yes` there is no question, and no way to connect.
- **SSH agent forwarding** is only used if your `~/.ssh/config` or you allow
  it for that server. Copying directly between two servers also forwards the
  agent to the source server, for that copy only. Root on a server can use a
  forwarded agent while the connection is open, so allow it only for servers
  you trust.

## Root mode

After `sudo -s`, `sudo -i`, or `su` in the built-in terminal, the file panels
of that computer or server can work as root too, until you leave the root shell.

- You type the password only in the terminal. `sudo` or `su` reads it;
  DirHatch does not ask for it or store it.
- The root shell starts an SFTP server as root and offers it to DirHatch
  through two named pipes. Only your own user can open them, and only root can
  replace them. DirHatch checks this before it uses them, so text printed in
  the terminal cannot fake a root panel.
- The SFTP server stops about a second after the root shell exits.
- In a folder that other users can change (for example `/home/bob/x` or
  `/var/www`), they could swap a folder for a link while a copy, a delete, or
  a save runs as root, and make it change other files. DirHatch asks before
  it works in such a folder as root.

While a root shell is open, other programs that run as your user may be able
to use its rights, as with any `sudo` session. To turn root mode off, add
`export DIRHATCH_SUDO_HOOKS=0` to your shell's startup file.

## What is not a vulnerability

- Attacks that need control of your user account or of root on your computer:
  such an attacker can already do everything DirHatch can.
- A server you allowed agent forwarding for using your agent.
- A command that you typed or confirmed yourself.

If you are not sure, report it privately anyway.
