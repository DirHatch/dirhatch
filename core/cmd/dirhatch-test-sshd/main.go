// SPDX-License-Identifier: MPL-2.0

// Command dirhatch-test-sshd runs the test SSH server for the desktop app's
// tests. It is not shipped. It prints
//
//	PORT <port>
//	HOSTKEY <public key in authorized_keys format>
//
// and serves until its standard input closes.
package main

import (
	"bufio"
	"flag"
	"fmt"
	"io"
	"log"
	"os"

	"golang.org/x/crypto/ssh"

	"github.com/DirHatch/dirhatch/core/internal/testsshd"
)

func main() {
	user := flag.String("user", "", "required user name (empty: any)")
	password := flag.String("password", "", "password to accept")
	root := flag.String("root", "", "folder SFTP starts in")
	flag.Parse()

	server, err := testsshd.Start(testsshd.Options{User: *user, Password: *password, Root: *root})
	if err != nil {
		log.Fatal(err)
	}
	out := bufio.NewWriter(os.Stdout)
	fmt.Fprintf(out, "PORT %d\nHOSTKEY %s", server.Port(), ssh.MarshalAuthorizedKey(server.HostKey.PublicKey()))
	out.Flush()

	_, _ = io.Copy(io.Discard, os.Stdin)
	server.Close()
}
