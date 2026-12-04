// SPDX-License-Identifier: BSD-3-Clause
package netmon

import (
	"net"
	"tailscale.com/envknob"
	"testing"
)

func TestWANCarrierPolicy(t *testing.T) {
	envknob.SetenvForTest(t, "TS_WAN_INTERFACE", "uplink0")
	state := func(flags net.Flags) *State {
		return &State{HaveV4: true, WANCarrierUp: flags&net.FlagRunning != 0, Interface: map[string]Interface{
			"lan0":    {Interface: &net.Interface{Name: "lan0", Flags: net.FlagUp | net.FlagRunning}},
			"uplink0": {Interface: &net.Interface{Name: "uplink0", Flags: flags}},
		}}
	}
	up, down := state(net.FlagUp|net.FlagRunning), state(net.FlagUp)
	if !up.AnyInterfaceUp() || down.AnyInterfaceUp() {
		t.Fatal("LAN must not keep an unplugged WAN online")
	}
	if (&State{HaveV4: true}).AnyInterfaceUp() {
		t.Fatal("missing selected uplink must be offline")
	}
	if (&ChangeDelta{old: up, new: down}).isInterestingInterfaceChange() != true {
		t.Fatal("carrier loss must wake network consumers")
	}
	if (&ChangeDelta{old: down, new: up}).isInterestingInterfaceChange() != true {
		t.Fatal("carrier return must wake network consumers")
	}
	up.WANBootBlocked = true
	if up.AnyInterfaceUp() {
		t.Fatal("unconfirmed boot policy must block network work")
	}
	up.WANBootBlocked = false
	var absent *State
	if absent.AnyInterfaceUp() {
		t.Fatal("nil state must be offline")
	}
	envknob.SetenvForTest(t, "TS_WAN_INTERFACE", "")
	if !down.AnyInterfaceUp() {
		t.Fatal("unconfigured hosts must retain upstream behavior")
	}
}
