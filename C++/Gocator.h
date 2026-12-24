#ifndef GOCATOR_H
#define GOCATOR_H

#include <string>
#include <memory>
#include <functional>
#include <cstdint>
#include <vector>
#include <optional>
#include <stdexcept>

#include "GocatorTypes.h"

namespace gocator {
/** @brief Stage whose outer SDK operation failed while preparing acquisition output. */
enum class OutputPreparationFailure { Preparation, Enable, Registration };
}

namespace GoPxLSdk
{
class GoDataSet;
}

/** @brief Live producer counters for the Gocator device statusbar. */
struct GocatorRuntimeDiagnostics
{
    bool grabbing = false;
    std::uint64_t delivered = 0;
    std::uint64_t failed = 0;
    bool stopFailed = false;
    std::string stopError;
};

class Gocator
{
public:
    using CallbackId = size_t;

    Gocator();
    /** @brief Creates an instance with an optional non-throwing output failure observer. */
    explicit Gocator(std::function<void(gocator::OutputPreparationFailure)> outputFailure);
    ~Gocator();

    enum Status {
        GrabbingStatus,
        ConnectionStatus,
        ControlStatus
    };

    enum class GrabFailure {
        OutputPreparation, StateUnknown, GdpConnect, Attach, AlreadyRunning,
        StartRefused, StartUncertain, PriorStopUncertain, ReceiveStart
    };

    class GrabError final : public std::runtime_error
    {
    public:
        GrabError(GrabFailure failure, const std::string& reason, const bool mayHaveEffect)
            : std::runtime_error(reason), _failure(failure), _mayHaveEffect(mayHaveEffect) {}
        [[nodiscard]] GrabFailure failure() const noexcept { return _failure; }
        [[nodiscard]] bool mayHaveEffect() const noexcept { return _mayHaveEffect; }

    private:
        GrabFailure _failure;
        bool _mayHaveEffect;
    };

    struct DeviceInfo {
        std::string address;
        std::string model;
        std::string serial;
        bool isVirtual = false;
        std::uint16_t controlPort = gocator::kDefaultControlPort;
    };

    /** @brief Copies the logical connection and its generation under one lock. */
    struct ConnectionSnapshot {
        bool opened = false;
        std::uint64_t generation = 0;
        std::string address;
        std::string targetId;
    };

    /** @brief Formats the stable human-readable target label shared by UI and API surfaces. */
    static std::string formatDeviceName(const std::string& model, const std::string& serial,
        const std::string& address, bool isVirtual = false);

    enum ScanMode {
        ProfileMode = 0,
        SurfaceMode = 1
    };

    enum class ParameterTarget {
        System,
        Scanner,
        Sensor
    };

    /** @brief Copies the official GoSystem state without confusing GDP activity with sensor state. */
    struct SystemState {
        std::uint64_t connectionGeneration = 0;
        enum class Running { Ready, Running, Conflict } running = Running::Ready;
        bool quickEditEnabled = false;
    };

    /**
     * @brief Copies the SDK outcome of one scanner or sensor resource write.
     * @note `applied` is true only when GoPxL acknowledged the patch. `mayHaveApplied` marks an
     *       exception after dispatch, where the device state cannot be established.
     */
    struct ParameterWriteResult {
        bool applied = false;
        bool mayHaveApplied = false;
        std::string error; ///< SDK reason when `applied` is false; empty on success.
    };

    /** @brief Distinguishes pre-command observation failure from uncertain SDK mutation. */
    class SystemControlError : public std::runtime_error {
    public:
        SystemControlError(const std::string& message, bool mayHaveApplied)
            : std::runtime_error(message), mayHaveApplied(mayHaveApplied) {}
        bool mayHaveApplied;
    };

    /** @brief Calls GoSystem::RunningState and QuickEditEnabled; throws on disconnection/SDK failure. */
    SystemState systemState() const;
    /** @brief Calls EnableQuickEdit/DisableQuickEdit; query systemState() for actual readback.
     *  @note Optional expected state is checked under the same control lock before effects.
     */
    void setQuickEditEnabled(bool enabled, std::optional<SystemState> expected = {});

    using StatusCallback = std::function<void(Status status, bool on)>;
    CallbackId registerStatusCallback(StatusCallback cb);
    bool deregisterStatusCallback(CallbackId id);
    void clearStatusCallbacks();

    /** @brief The dataset is borrowed for the duration of the callback. Do not destroy its Gocator here. */
    using GrabCallback = std::function<void(const GoPxLSdk::GoDataSet& dataSet, size_t frameSeq)>;
    CallbackId registerGrabCallback(GrabCallback cb);
    bool deregisterGrabCallback(CallbackId id);
    void clearGrabCallbacks();

    std::vector<DeviceInfo> discoverDevices(std::string* error = nullptr);

    /** @brief Copies the cached discovery result without a network refresh. */
    std::vector<DeviceInfo> cachedDevices() const;
    /** @brief Replaces the cached discovery result, normally from an initial session discovery. */
    void setCachedDevices(std::vector<DeviceInfo> devices);

    bool open(const std::string& ipAddress);
    /** @brief Opens one address (discovered or not) and copies the SDK reason on refusal. */
    bool open(const std::string& ipAddress, std::string* error);
    bool isOpened() const;
    /** @brief Copies the connection state and generation for lifecycle consumers. */
    ConnectionSnapshot connectionSnapshot() const;
    /** @brief Closes synchronously. From this Gocator's grab callback, rejects without changes:
     * throws std::logic_error if throwOnFailure is true, otherwise logs and returns. */
    void close(bool throwOnFailure = false);

    /** @brief Serializes discovery, connect and disconnect across GUI and API surfaces. */
    bool tryBeginControl();
    void endControl();
    bool controlBusy() const noexcept;

    [[nodiscard]] ParameterWriteResult setScanLengthMm(double length);
    [[nodiscard]] ParameterWriteResult setScanMode(ScanMode mode);
    [[nodiscard]] ParameterWriteResult setExposureUs(int exposure);
    [[nodiscard]] ParameterWriteResult setIntensityEnabled(bool enable);
    [[nodiscard]] ParameterWriteResult setUniformSpacingEnabled(bool enable);

    /**
     * Reads the JSON schema exposed by a scanner or sensor resource.
     *
     * @param target Resource family to inspect.
     * @return JSON schema, or an empty object when the resource is unavailable.
     */
    std::string getParametersSchema(ParameterTarget target) const;

    /**
     * Reads current values exposed by a scanner or sensor resource.
     *
     * @param target Resource family to inspect.
     * @param error When given, receives the failure reason (for example "Gocator is
     *              disconnected.") instead of the caller only seeing an empty object.
     * @return Resource data as JSON, or an empty object when unavailable.
     */
    std::string getParametersData(ParameterTarget target, std::string* error = nullptr) const;

    /**
     * Applies one JSON value to a scanner or sensor resource path.
     *
     * @param target Resource family receiving the patch.
     * @param path JSON pointer relative to that resource.
     * @param jsonValue Serialized JSON value.
     * @return The SDK outcome. A refusal keeps the SDK reason and never claims an effect; a
     *         dispatched exception sets `mayHaveApplied` because the device state is unknown.
     * @note GoPxL decides whether the write is allowed while acquisition runs; this call never
     *       applies a blanket running-state refusal.
     */
    [[nodiscard]] ParameterWriteResult setParameterValue(ParameterTarget target, const std::string& path,
        const std::string& jsonValue);

    std::string getParametersSchema(const std::string& type) const;
    std::string getParametersData(const std::string& type) const;
    [[nodiscard]] ParameterWriteResult setParameterValue(const std::string& type, const std::string& path,
        const std::string& jsonValue);

    /** @brief Notified on a vendor thread (under a vendor lock) when the sensor reports a Scanner or
     *         Sensor resource change. The callback must be fast and must not call back into this
     *         object; hand the work to the owning thread instead.
     */
    using ResourceChangeCallback = std::function<void(ParameterTarget)>;
    /** @brief Notified on a vendor I/O thread when the connection drops. Same rules as above. */
    using DisconnectCallback = std::function<void()>;

    /**
     * @brief Subscribes the managed Scanner, Sensor and System resources so later reads see remote
     *        changes, and registers change/disconnect callbacks for them. Call while opened.
     * @note Each subscription stands alone: a resource that cannot be observed right now is named
     *       in @p error and skipped without removing the others or the disconnect handler.
     * @return False only when neither the disconnect handler nor any resource subscription could
     *         be established; @p error then names every failure. The connection stays usable,
     *         only the named change notifications are missing until a retry succeeds.
     */
    bool subscribeToParameterChanges(ResourceChangeCallback onChange, DisconnectCallback onDisconnect = {},
        std::string* error = nullptr);
    /**
     * @brief Retries only the parameter subscriptions still missing after
     *        subscribeToParameterChanges(). Call on the owning thread when a missing
     *        resource may have become observable, for example at capture start.
     * @return True when every subscription is established; @p error names the rest.
     */
    bool retryParameterSubscriptions(std::string* error = nullptr);
    /**
     * @brief Removes the subscriptions and callbacks and returns only after the last running
     *        notification or disconnect callback ended, so no callback can reach the caller
     *        afterwards. Safe to call repeatedly and while closed.
     */
    void unsubscribeFromParameterChanges();
    /** @brief Drops the cached schema and data of one resource so the next read re-fetches it. */
    void invalidateParameterCache(ParameterTarget target);

    /** @brief Returns whether this call started receiving, even if a finite grab already ended. */
    bool grab(size_t frames = 0);
    /** @brief Stops synchronously. From this Gocator's grab callback, throws std::logic_error without changes. */
    void stop();
    bool isGrabbing() const;
    /** @brief Returns live producer counters for the device statusbar. */
    [[nodiscard]] GocatorRuntimeDiagnostics runtimeDiagnostics() const;

    std::string getConnectedAddress() const;
    DeviceInfo getConnectedDeviceInfo() const;
    /** @brief Reads which sensor produces the data with one REST request; empty when disconnected. */
    [[nodiscard]] gocator::SensorIdentity sensorIdentity() const;

    /** @brief Receives a message of this module; may be called from any thread. */
    using Log = std::function<void(const std::string& message, bool warning)>;
    /**
     * @brief Sets where the messages of all instances go; without it they are dropped.
     * @note A failure that a call returns or throws is not reported here as well.
     */
    static void setLog(Log log);
    static void syslog(const std::string& message, bool warning = false);

private:
    friend class GocatorConnectionControlTests;
    friend class GocatorConnectionStateTests;
    friend class GocatorPluginLogicTests;
    /** @brief Test seam: installs subscription callbacks without a connection. */
    void installSubscriptionCallbacksForTest(ResourceChangeCallback onChange, DisconnectCallback onDisconnect);
    /** @brief Test seam: delivers one resource-change notification through the production gate. */
    void notifyResourceChangedForTest(ParameterTarget target);
    /** @brief Test seam: delivers one disconnect notification through the production gate. */
    void notifyDisconnectedForTest();
    /** @brief Test seam: holds the connection control lock while the callbacks run. */
    void holdControlForTest(const std::function<void()>& entered, const std::function<void()>& release);
    /** @brief Test seam: delivers a synthetic dataset through the production receiver. */
    void receiveDataForTest(const GoPxLSdk::GoDataSet& dataSet);
    /** @brief Test seam: publishes one status transition to registered observers. */
    void notifyStatusForTest(Status status, bool on);

    struct Impl;
    std::unique_ptr<Impl> _impl;
};

#endif // GOCATOR_H
