// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"errors"
	"io/fs"
	"os"
)

var errNoReader = errors.New("no reader")

func openPipeNonblock(string) (*os.File, error) { return nil, errors.ErrUnsupported }

func localUID(fs.FileInfo) (uint32, bool) { return 0, false }
