#pragma once

// Licence gate wiring for the bewst.me executor CLI (rbx-exec.exe).
//
// Release builds require an unlock before any command that touches the client,
// the injected runtime or Roblox itself. Dev builds (BEWST_DEV) answer every
// call as authorised and never open a locker.
//
// The GUI drives the same gate through the machine-readable subcommands
// (`rbx-exec auth begin|poll|redeem|status`) so there is exactly one
// implementation of the wire contract in the product.

namespace auth_cli
{
    // `rbx-exec auth <status|begin|poll|redeem|premium|login|logout|consume>`
    int Run(int argc, wchar_t** argv);

    // True when this process may run a guarded command. Release builds consult
    // the stored launch record and fall back to the interactive console unlock;
    // dev builds always return true.
    bool ensure_authorized();

    // Consumes the single-use launch session exactly once, immediately before
    // the injector touches the client. A record that was already consumed stays
    // authorised until the server's expiry stamp.
    bool consume_launch();
}
