package main

// consoleModel names the console this build is for. The PS4 build
// (tools/build-payload-ps4-linux.sh) sets it with
// -ldflags "-X main.consoleModel=ps4"; everything else is the PS5 build.
var consoleModel = "ps5"

// onPS4 reports whether this is the PS4 build.
func onPS4() bool { return consoleModel == "ps4" }

// ps4RemotePlayUDPPorts are the UDP ports of PS4 Remote Play: registration
// (9295), the stream (9296), control (9297) and discovery (987). TCP 9295 is
// covered by the TCP forwarding.
var ps4RemotePlayUDPPorts = []uint16{9295, 9296, 9297, 987}

// defaultUDPPorts is the Remote Play UDP list for this console.
func defaultUDPPorts() []uint16 {
	if onPS4() {
		return ps4RemotePlayUDPPorts
	}
	return remotePlayUDPPorts
}
