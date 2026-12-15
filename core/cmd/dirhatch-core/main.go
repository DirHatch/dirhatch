// SPDX-License-Identifier: MPL-2.0

// Command dirhatch-core is the DirHatch core process. The desktop app starts
// it and talks to it over stdin and stdout. Logs go to stderr.
package main

import (
	"context"
	"fmt"
	"log/slog"
	"os"

	"github.com/DirHatch/dirhatch/core/internal/buildinfo"
	"github.com/DirHatch/dirhatch/core/internal/ipc"
)

func main() {
	if len(os.Args) > 1 && os.Args[1] == "--version" {
		fmt.Printf("dirhatch-core %s (build %s)\n", buildinfo.Version, buildinfo.BuildID)
		return
	}
	// A root shell on this computer starts the core as its SFTP server when
	// the system has none (see lend.sh in the shell integration).
	if len(os.Args) > 1 && os.Args[1] == "sftp-server" {
		if err := serveSFTP(os.Stdin, os.Stdout); err != nil {
			fmt.Fprintln(os.Stderr, "dirhatch-core sftp-server:", err)
			os.Exit(1)
		}
		return
	}

	log := slog.New(slog.NewTextHandler(os.Stderr, nil))
	log.Info("core started", "version", buildinfo.Version, "build", buildinfo.BuildID)

	srv := ipc.NewServer(os.Stdin, os.Stdout, log, buildinfo.BuildID, buildinfo.Version)
	if err := srv.Serve(context.Background()); err != nil {
		log.Error("core stopped", "err", err)
		os.Exit(1)
	}
	log.Info("UI closed the connection, core exiting")
}
