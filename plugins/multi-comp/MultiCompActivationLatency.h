#pragma once

// CLAP may publish a new delay only during activation. The processor owns the
// timing calculation. The wrapper owns the host restart and latency callbacks.
class MultiCompActivationLatency
{
public:
    virtual ~MultiCompActivationLatency() = default;
    virtual int requestedLatencySamples() const noexcept = 0;

    void useActivationLatency() noexcept { latchLatency = true; }
    int activationLatencySamples() const noexcept { return activationLatency; }

protected:
    bool latchLatency = false;  // Set during CLAP init, before the first prepare.
    int activationLatency = 0;  // Written during prepare, read while active.
};
