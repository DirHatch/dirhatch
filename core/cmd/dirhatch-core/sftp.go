// SPDX-License-Identifier: MPL-2.0

package main

import (
	"errors"
	"io"

	"github.com/pkg/sftp"
)

// serveSFTP speaks SFTP on in and out until in ends, like OpenSSH's
// sftp-server.
func serveSFTP(in io.Reader, out io.WriteCloser) error {
	server, err := sftp.NewServer(struct {
		io.Reader
		io.WriteCloser
	}{in, out})
	if err != nil {
		return err
	}
	if err := server.Serve(); err != nil && !errors.Is(err, io.EOF) {
		return err
	}
	return nil
}
