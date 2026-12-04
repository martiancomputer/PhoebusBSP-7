// SPDX-License-Identifier: BSD-3-Clause
package store

import (
	"errors"
	"os"
	"path/filepath"
	"tailscale.com/ipn"
	"testing"
)

func TestPersistentWriteFailureKeepsConfirmedCache(t *testing.T) {
	for _, remove := range []bool{false, true} {
		t.Run(map[bool]string{false: "replace", true: "remove"}[remove], func(t *testing.T) {
			root := t.TempDir()
			active := filepath.Join(root, "active")
			parked := filepath.Join(root, "parked")
			path := filepath.Join(active, "state")
			state, err := NewFileStore(t.Logf, path)
			if err != nil {
				t.Fatal(err)
			}
			const key = ipn.StateKey("test-key")
			if err := state.WriteState(key, []byte("confirmed")); err != nil {
				t.Fatal(err)
			}
			if err := os.Rename(active, parked); err != nil {
				t.Fatal(err)
			}
			candidate := []byte("candidate")
			if remove {
				candidate = nil
			}
			if err := state.WriteState(key, candidate); err == nil {
				t.Fatal("write unexpectedly succeeded without its parent directory")
			}
			got, err := state.ReadState(key)
			if err != nil || string(got) != "confirmed" {
				t.Fatalf("failed write changed cache: %q, %v", got, err)
			}
			if err := os.Rename(parked, active); err != nil {
				t.Fatal(err)
			}
			if err := state.WriteState(key, candidate); err != nil {
				t.Fatal(err)
			}
			reopened, err := NewFileStore(t.Logf, path)
			if err != nil {
				t.Fatal(err)
			}
			got, err = reopened.ReadState(key)
			if remove {
				if !errors.Is(err, ipn.ErrStateNotExist) {
					t.Fatalf("removed key returned %q, %v", got, err)
				}
			} else if err != nil || string(got) != "candidate" {
				t.Fatalf("retry was not persisted: %q, %v", got, err)
			}
			info, err := os.Stat(path)
			if err != nil || info.Mode().Perm() != 0600 {
				t.Fatalf("unsafe state permissions: %v, %v", info, err)
			}
		})
	}
}
