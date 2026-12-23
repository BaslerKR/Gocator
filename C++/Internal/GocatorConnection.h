#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "GocatorTypes.h"
#include "Internal/GocatorSystemControl.h"
#include "Internal/GocatorSystemStartOwnership.h"

namespace GoPxLSdk
{
class GoSystem;
}

namespace gocator
{

/**
 * @brief Tests that a TCP connection to @p address:@p port is accepted within 5 seconds.
 *
 * `GoSystem::Connect()` has no timeout of its own: against an address that does not answer
 * it blocks on TCP retransmission for about two minutes, past every caller deadline. This
 * probe (one short-lived kApi TCP connection, always destroyed) fails first with one clear
 * message naming address and port. Throws std::invalid_argument for an invalid address
 * text and std::runtime_error when nothing accepts the connection in time.
 */
void ensureControlPortReachable(const std::string& address, std::uint16_t port);

enum class GocatorStartResult {
    Started, AlreadyRunning, Refused, StateUnknown, StartUncertain, PriorStopUncertain
};
enum class GocatorStopResult {
    Stopped, NotOwned, Refused, Uncertain
};

class GocatorConnection
{
public:
    explicit GocatorConnection(GocatorConnectionConfig config);
    GocatorConnection(GocatorConnectionConfig config, std::unique_ptr<GocatorSystemControl> control);
    ~GocatorConnection();

    GocatorConnection(const GocatorConnection&) = delete;
    GocatorConnection& operator=(const GocatorConnection&) = delete;

    const GocatorConnectionConfig& config() const noexcept;

    void connect();
    void disconnect() noexcept;
    bool isConnected();
    bool isRunning();

    void start();
    GocatorStartResult tryStart();
    void attachToRunning();
    void stop();
    GocatorStopResult tryStop();
    void stopNoThrow() noexcept;
    std::string lastOperationError() const;

    std::uint16_t controlPort() const noexcept;
    std::uint16_t gdpPort();
    int commandTimeoutMs() const noexcept;

    GoPxLSdk::GoSystem& system();
    const GoPxLSdk::GoSystem& system() const;

private:
    GocatorConnectionConfig config_;
    std::unique_ptr<GoPxLSdk::GoSystem> system_;
    std::unique_ptr<GocatorSystemControl> control_;
    mutable std::mutex startMutex_;
    GocatorSystemStartOwnership startOwnership_;
    std::string lastOperationError_;
};

} // namespace gocator
