// SPDX-License-Identifier: MPL-2.0

package terminal

import (
	"context"
	"io"
	"sync"
)

// Shell is a running shell, local or on a server.
type Shell interface {
	// Write queues input; it never blocks and keeps the order.
	Write(data []byte)
	Resize(cols, rows int) error
	// Run copies output until the shell exits or ctx is cancelled, and
	// returns the exit code (-1 if killed).
	Run(ctx context.Context, output func([]byte)) int
	Program() string
	IntegrationScript() string
}

// InputQueue writes chunks to w in the order they were queued, without
// making the caller wait.
type InputQueue struct {
	w      io.Writer
	mu     sync.Mutex
	cond   *sync.Cond
	chunks [][]byte
	done   bool
}

// NewInputQueue starts writing queued input to w.
func NewInputQueue(w io.Writer) *InputQueue {
	q := &InputQueue{w: w}
	q.cond = sync.NewCond(&q.mu)
	go q.run()
	return q
}

// Write queues a copy of data.
func (q *InputQueue) Write(data []byte) {
	q.mu.Lock()
	defer q.mu.Unlock()
	if q.done {
		return
	}
	q.chunks = append(q.chunks, append([]byte(nil), data...))
	q.cond.Signal()
}

// Close stops writing; queued input is dropped.
func (q *InputQueue) Close() {
	q.mu.Lock()
	q.done = true
	q.cond.Broadcast()
	q.mu.Unlock()
}

func (q *InputQueue) run() {
	for {
		q.mu.Lock()
		for len(q.chunks) == 0 && !q.done {
			q.cond.Wait()
		}
		if q.done {
			q.mu.Unlock()
			return
		}
		chunk := q.chunks[0]
		q.chunks = q.chunks[1:]
		q.mu.Unlock()
		if _, err := q.w.Write(chunk); err != nil {
			return
		}
	}
}
