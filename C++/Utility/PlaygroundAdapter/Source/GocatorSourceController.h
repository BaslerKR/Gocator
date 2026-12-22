#pragma once
#include "DeviceRuntime/Contract/AbstractSourceController.h"
#include "Gocator.h"
#include "DeviceRuntime/Contract/DeviceConnectionControl.h"
#include "DeviceRuntime/Contract/DeviceFrameFieldDictionary.h"
#include "DeviceRuntime/Contract/DeviceImageDiagnostics.h"
#include "DeviceRuntime/Contract/DeviceParameterControl.h"
#include "DeviceRuntime/Contract/DeviceParameterQuery.h"
#include "DeviceRuntime/Contract/FrameContextClient.h"
#include "GocatorParameterNotifications.h"
#include "GocatorParameterTree.h"
#include "engine/GraphicsFrameAdapter.h"
#include <QFuture>
#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class GocatorGraphicsFrameStream;
struct GocatorRangeRejection;
struct GocatorImageRejection;

class GocatorSourceController : public AbstractSourceController, public IDeviceParameterControl, public IDeviceParameterQuery,
                                public IDeviceConnectionControl, public IFrameContextClient,
                                public IDeviceFrameFieldDictionary {
    Q_OBJECT
    Q_INTERFACES(IDeviceParameterControl IDeviceParameterQuery IDeviceConnectionControl IFrameContextClient
                 IDeviceFrameFieldDictionary)
public:
    using ParameterCompletion = IDeviceParameterControl::Completion;
    using ChangeListener = IDeviceParameterControl::ChangeListener;
    using QueryCompletion = IDeviceParameterQuery::PageCompletion;
    using ConnectionCompletion = IDeviceConnectionControl::Completion;
    using TargetsCompletion = IDeviceConnectionControl::TargetsCompletion;

    /** @brief Copies the typed target catalog of one discovered device list. */
    static DeviceConnectionTargets catalogTargets(const std::vector<Gocator::DeviceInfo>& devices);

    explicit GocatorSourceController(Gocator* gocator, QObject* parent = nullptr,
                                     DeviceRangeRejectionSink rangeRejectionSink = nullptr,
                                     DeviceImageRejectionSink imageRejectionSink = nullptr);
    ~GocatorSourceController() override;

    /** @brief Copies producer counters used by the device statusbar. */
    std::optional<SourceRuntimeDiagnostics> sourceRuntimeDiagnostics(unsigned sourceIndex) const override;
    void start() override;
    void stop() override;
    bool isGrabbing() const override;
    void setFrameConsumer(FrameConsumer consumer) override;
    bool supports3D() const override { return true; }

    /** @brief Observes the System, Scanner and Sensor resource trees independently of widget visibility. */
    DeviceParameterResult requestParameters(InventoryCompletion completion) override;
    /** @brief Reads one exact connection-scoped parameter in the current connection generation. */
    DeviceParameterResult requestReadParameter(DeviceParameterTarget target, ParameterCompletion completion) override;
    /** @brief Writes one parameter through the SDK with fresh validation and actual readback. */
    DeviceParameterResult requestWriteParameter(DeviceParameterTarget target, DeviceParameterValue value,
        std::optional<std::uint64_t> expectedRevision, ParameterCompletion completion) override;
    /** @brief Rejects commands: GoSystem exposes no software-trigger command. */
    DeviceParameterResult requestExecuteParameter(DeviceParameterTarget target,
        std::optional<std::uint64_t> expectedRevision, ParameterCompletion completion) override;
    /** @brief Starts one module-owned observation subscription and its initial snapshot. */
    DeviceParameterResult requestParameterChanges(std::string connectionId,
        std::string subscriptionId, ChangeListener delivery) override;
    /** @brief Stops delivery for one subscription and completes after the module drained it. */
    DeviceParameterResult releaseParameterChanges(std::string connectionId,
        std::string subscriptionId, ParameterCompletion completion) override;
    /** @brief Copies one bounded page from the exact live connection and optional scope/name. */
    DeviceParameterResult requestParameterPage(DeviceParameterQueryFilter filter,
        std::optional<DeviceParameterQueryContinuation> continuation,
        QueryCompletion completion) override;

    /** @brief Declares discovery, address connect and disconnect while the session exists. */
    DeviceConnectionCapabilities connectionCapabilities() const override;
    /** @brief Copies the cached discovery catalog without refreshing it. */
    DeviceConnectionResult requestConnectionTargets(TargetsCompletion completion) override;
    /** @brief Copies the logical connection and producer counters without SDK waits. */
    DeviceConnectionResult requestConnectionState(IDeviceConnectionControl::Completion completion) override;
    /** @brief Refreshes discovery while disconnected and idle. */
    DeviceConnectionResult requestDiscover(TargetsCompletion completion) override;
    /** @brief Opens one exact cached target or an undiscovered address while disconnected. */
    DeviceConnectionResult requestConnect(std::string targetId, IDeviceConnectionControl::Completion completion) override;
    /** @brief Closes the exact current connection while acquisition is stopped. */
    DeviceConnectionResult requestDisconnect(std::string connectionId, IDeviceConnectionControl::Completion completion) override;
    /** @brief Admits one frame acquisition and completes after the producer delivered it. */
    DeviceConnectionResult requestSingle(std::string connectionId, IDeviceConnectionControl::Completion completion) override;
    /** @brief Admits continuous acquisition on the exact connection. */
    DeviceConnectionResult requestLiveStart(std::string connectionId, IDeviceConnectionControl::Completion completion) override;
    /** @brief Admits stopping continuous acquisition on the exact connection. */
    DeviceConnectionResult requestLiveStop(std::string connectionId, IDeviceConnectionControl::Completion completion) override;

    /** @brief Installs or clears the whole-frame context source used for subsequent acquisitions. */
    void setFrameContextSource(std::shared_ptr<GraphicsFrameContextSource> source) override;
    /** @brief Copies the immutable Gocator frame field dictionary for the session. */
    DeviceFrameFieldDictionary frameFieldDictionary() const override;
    /** @brief Copies frames dropped due to frame-context exhaustion or storage refusal in the current run. */
    [[nodiscard]] std::uint64_t droppedFrames() const noexcept;

signals:
    /** @brief Publishes a completed discovery cache change for presentation observers. */
    void inventoryChanged();

private:
    friend class GocatorParameterControlTests;
    friend class GocatorConnectionControlTests;
    friend class GocatorParameterLoopbackTests;
    friend class GocatorParameterNotificationTests;
    friend struct GocatorParameterTestAccess;

    /** @brief One admitted single run; defined with the acquisition members. */
    struct SingleRun;

    /** @brief One resource schema/data pair copied from the SDK. */
public:
    struct ResourceSnapshot {
        std::string schema;
        std::string data;
    };
private:

    /** @brief Last committed state of one flattened resource leaf. */
    struct ObservedParameter {
        std::uint64_t revision = 0;
        DeviceParameterDescriptor descriptor;
        QJsonValue rawValue;
        std::vector<QJsonValue> enumRawValues;
        bool present = false;
    };

    /** @brief Staged System observation; committed only after every selected scope reads. */
    struct StagedSystemObservation {
        std::vector<DeviceParameterDescriptor> parameters;
        std::optional<Gocator::SystemState> state;
        std::uint64_t parameterRevision = 0;
        std::vector<std::string> order;
        /** @brief Whether the ordered exact System targets changed. */
        bool inventoryChanged = false;
    };

    /** @brief Staged resource observation; applied only after every selected scope reads. */
    struct StagedResourceObservation {
        std::map<std::string, ObservedParameter> updates;
        std::vector<std::string> order;
        /** @brief Whether the ordered exact targets of this scope changed. */
        bool inventoryChanged = false;
    };

    /** @brief Result of one full observation. */
    struct Observation {
        std::vector<DeviceParameterDescriptor> parameters;
        std::vector<gocator::ResourceParameter> resourceParameters;
        std::optional<Gocator::SystemState> systemState;
        std::string connectionId;
        std::uint64_t inventoryRevision = 0;
        bool staleConnection = false;
    };

    // Copied control callbacks keep SDK I/O separate from contract validation.
    std::function<Gocator::SystemState()> _readSystem;
    std::function<void(bool, std::optional<Gocator::SystemState>)> _writeQuickEdit;
    std::function<bool()> _systemConnected;
    std::function<ResourceSnapshot(Gocator::ParameterTarget)> _readResource;
    std::function<Gocator::ParameterWriteResult(Gocator::ParameterTarget, const std::string&,
        const std::string&)> _writeParameter;
    /** @brief Owns one accepted worker and drains it before controller destruction. */
    DeviceParameterResult scheduleParameterWork(std::function<void()> work);
    DeviceParameterResult parameterWork(DeviceParameterTarget target,
        std::optional<DeviceParameterValue> value, std::optional<std::uint64_t> revision, ParameterCompletion completion);
    /** @brief Stages one System observation against the committed cache without mutating it. */
    StagedSystemObservation stageSystem(const Gocator::SystemState& state,
        const std::string& connectionId);
    /** @brief Observes every resource scope and publishes differences under one cycle lock.
     *  @param snapshot When true, queues a complete snapshot instead of only the differences.
     */
    Observation observeAll(bool snapshot = false);
    /** @brief Observes selected scopes under one cycle lock, stamping the coherent inventory revision.
     *  @note Selected scopes are read and staged first; a failure in any selected scope discards
     *        every staged update so no change is committed under the previous inventory revision.
     *        A connection reset is committed as a safe invalidation before the reads.
     */
    Observation observeSelection(bool includeSystem, bool includeScanner, bool includeSensor,
        const std::string* expectedConnectionId, bool publish, bool snapshot);
    /** @brief Reads and flattens one resource scope without touching the observation cache. */
    std::vector<gocator::ResourceParameter> readResource(Gocator::ParameterTarget target,
        const std::string& scope, const std::string& connectionId);
    /** @brief Stages one flattened resource scope against the committed cache and appends its
     *  descriptors to @p observation. Any schema-only descriptor change or raw-value change
     *  advances only that leaf's revision; an appearance, removal, reorder or selector
     *  change marks the staged scope inventory-changed.
     */
    StagedResourceObservation stageResource(std::vector<gocator::ResourceParameter> flattened,
        const std::string& scope, Observation* observation);
    /** @brief Advances the nonzero coherent revision under the observation lock. */
    std::uint64_t nextInventoryRevisionLocked();
    /** @brief Builds one complete snapshot from the last observation, never calling the SDK. */
    DeviceParameterChange snapshotChange(const std::string& connectionId,
        const std::string& subscriptionId) const;
    /** @brief Publishes differences from the last published catalog while the cycle lock is held. */
    void publishDifferencesLocked(const Observation& observation);
    /** @brief Starts the module-owned observation thread; the caller must not hold a lock. */
    void startObservationThread();
    /** @brief Requests an immediate observation pass (for example after acquisition stops). */
    void wakeObservationThread();
    /** @brief Stops and joins the observation thread. */
    void stopObservationThread();
    /** @brief Runs observation, notification and drain until no subscription remains. */
    void observationLoop();
    QFuture<void> _parameterWork;
    std::atomic<bool> _parameterBusy{false};
    std::string _parameterIdentity;
    std::optional<Gocator::SystemState> _lastSystemState;
    std::uint64_t _parameterRevision = 0;
    std::uint64_t _inventoryRevision = 0;
    bool _inventoryRevisionExhausted = false;
    mutable std::mutex _observationMutex;
    /** @brief Serializes one complete read cycle so observations and publications stay ordered. */
    std::mutex _observationCycleMutex;
    std::map<std::string, DeviceParameterDescriptor> _publishedParameters;
    std::map<std::string, ObservedParameter> _observedParameters;
    /** @brief Last committed leaf-key order per scope; a reorder advances the inventory revision. */
    std::map<std::string, std::vector<std::string>> _observedOrder;
    std::vector<DeviceParameterDescriptor> _lastCatalog;
    std::string _lastConnectionId;
    /** @brief Connection that owns the current subscriptions; used to terminate them on failure. */
    std::string _notificationConnectionId;
    gocator::ParameterNotificationHub _notifications;
    std::thread _observationThread;
    mutable std::mutex _observationThreadMutex;
    std::condition_variable _observationWake;
    bool _observationStop = false;
    bool _observationRunning = false;
    bool _observationSnapshotPending = false;
    std::chrono::milliseconds _observationInterval{1000};
    void registerCallbacks();
    void deregisterCallbacks();

    /** @brief Isolates lifecycle SDK work behind copied observations and admission seams. */
    struct LifecycleBackend {
        std::function<Gocator::ConnectionSnapshot()> snapshot;
        std::function<std::vector<Gocator::DeviceInfo>()> cachedDevices;
        std::function<std::vector<Gocator::DeviceInfo>(std::string*)> discover;
        std::function<bool(const std::string&, std::string*)> open;
        std::function<void()> close;
        std::function<bool()> beginControl;
        std::function<void()> endControl;
        std::function<GocatorRuntimeDiagnostics()> diagnostics;
        std::function<bool(std::size_t frames)> grab;
        std::function<void()> stop;
    };
    enum class Lifecycle { Discover, Connect, Disconnect, Single, LiveStart, LiveStop };
    /** @brief Validates one lifecycle command, acquires the shared gate and schedules worker work. */
    DeviceConnectionResult admitLifecycle(Lifecycle operation, std::string argument,
        IDeviceConnectionControl::Completion completion, TargetsCompletion targetsCompletion);
    /** @brief Copies the logical connection from the shared facade and cached target facts. */
    DeviceConnectionState connectionState() const;
    /** @brief Copies the observed producer acquisition state without SDK waits. */
    bool liveActive() const;
    /** @brief Starts continuous acquisition while the caller owns the start reservation. */
    bool beginLive();
    /** @brief Starts one acquisition run through the shared SDK seam. */
    bool beginGrab(std::size_t frames);
    enum class SingleEvent { Delivered, StorageRefused, Ended, Stopped };
    /** @brief Applies an event to the matching Single and wakes its worker after releasing both locks. */
    void noteSingleEvent(SingleEvent event, std::uint64_t runGeneration = 0, std::string message = {});
    /** @brief Reports one producer frame for @p runGeneration so a matching pending single can complete. */
    void noteAcquisitionFrame(std::uint64_t runGeneration = 0);
    /** @brief Records a storage refusal message on the active single run when its generation matches. */
    void noteSingleStorageFailure(std::uint64_t runGeneration, std::string message);
    /** @brief Reports the producer's end transition so a pending single can complete. */
    void noteAcquisitionEnded();
    /** @brief Wakes a pending single with the explicit stopped outcome. */
    void noteAcquisitionStopped();
    /** @brief Closes one single run before its completion is delivered. */
    void finishSingle(const std::shared_ptr<SingleRun>& run);
    /** @brief Builds the opaque id from this controller and the module connection generation. */
    std::string currentConnectionId(std::uint64_t generation) const;
    std::optional<Gocator::DeviceInfo> cachedTarget(const std::string& targetId) const;

    struct ContextSourceState {
        std::shared_ptr<GraphicsFrameContextSource> source;
    };
    struct AcquisitionRun {
        std::uint64_t generation = 0;
        std::atomic<bool> active{true};
        std::atomic<bool> cancelled{false};
        std::atomic<bool> refusalLogged{false};
        std::shared_ptr<ContextSourceState> contextState;
    };

    [[nodiscard]] std::shared_ptr<ContextSourceState> activeContextSource(std::string* error) const;
    [[nodiscard]] bool isConnectedForGrab() const;
    void revokeActiveRun();
    void rebuildGraphicsStream(const std::shared_ptr<AcquisitionRun>& run);

    LifecycleBackend _lifecycle;
    bool _lifecycleAvailable = false;
    QFuture<void> _controlWork;

    Gocator* _gocator;
    /** @brief Immutable slot atomically snapshotted per frame so replacement never destroys an entered call. */
    std::shared_ptr<const FrameConsumer> _frameConsumer;
    std::atomic<bool> _isGrabbing{false};
    std::atomic<uint64_t> _frameSeq{0};
    std::atomic<uint64_t> _droppedFrames{0};

    /** @brief One admitted single run; the producer's frame and end transitions share it. */
    struct SingleRun {
        std::mutex mutex;
        std::condition_variable condition;
        std::uint64_t generation = 0;
        bool delivered = false;
        bool ended = false;
        bool stopped = false;
        std::string failureMessage;
    };
    std::shared_ptr<SingleRun> _singleRun;
    std::mutex _singleMutex;
    std::atomic<bool> _singleInFlight{false};
    /** @brief Serializes a source.start or live-start admission before the SDK grab begins. */
    std::atomic<bool> _acquisitionStarting{false};

    Gocator::CallbackId _statusCallbackId = 0;
    GraphicsFrameCallbackGate _statusCallbackGate;
    mutable std::mutex _contextMutex;
    std::shared_ptr<ContextSourceState> _contextSourceState;
    std::shared_ptr<AcquisitionRun> _activeRun;
    std::uint64_t _runGeneration = 0;
    std::mutex _streamMutex;
    std::unique_ptr<GocatorGraphicsFrameStream> _graphicsStream;
    const DeviceRangeRejectionSink _rangeRejectionSink;
    const DeviceImageRejectionSink _imageRejectionSink;
    std::array<std::atomic<std::uint64_t>,
        static_cast<std::size_t>(DeviceRangeRejection::StorageRefused) + 1> _rangeRejections{};
    std::array<std::atomic<std::uint64_t>,
        static_cast<std::size_t>(DeviceImageRejection::NoImage) + 1> _imageRejections{};
    void reportRangeRejection(const GocatorRangeRejection& rejection, std::size_t frameSequence) noexcept;
    void reportImageRejection(const GocatorImageRejection& rejection, std::size_t frameSequence) noexcept;
};
