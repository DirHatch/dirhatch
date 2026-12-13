// SPDX-License-Identifier: MPL-2.0

//go:build !windows

package remote

import (
	"errors"
	"net"
)

func dialAgentAddress(address string) (net.Conn, error) {
	if address == "" {
		return nil, errors.New("no SSH agent")
	}
	return net.Dial("unix", address)
}
