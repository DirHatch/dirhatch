// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"net"
	"time"

	"github.com/Microsoft/go-winio"
)

// The Windows OpenSSH agent listens on this named pipe.
const windowsAgentPipe = `\\.\pipe\openssh-ssh-agent`

func dialAgentAddress(address string) (net.Conn, error) {
	if address == "" {
		address = windowsAgentPipe
	}
	timeout := 2 * time.Second
	return winio.DialPipe(address, &timeout)
}
