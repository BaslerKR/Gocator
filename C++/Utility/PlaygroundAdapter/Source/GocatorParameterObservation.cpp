#include "GocatorSourceController.h"
#include "GocatorSystemParameters.h"

#include <QJsonDocument>
#include <QJsonParseError>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {

std::string scopeKey(const std::string& scope, const std::string& name)
{
    return scope + '\x1f' + name;
}

/** @brief Compares every descriptor field except the revision the observation cache stamps. */
bool sameDescriptorExceptRevision(const DeviceParameterDescriptor& left,
    const DeviceParameterDescriptor& right)
{
    return left.target.connectionId == right.target.connectionId
        && left.target.scope == right.target.scope
        && left.target.name == right.target.name
        && left.target.selectors == right.target.selectors
        && left.kind == right.kind
        && left.displayName == right.displayName
        && left.description == right.description
        && left.unit == right.unit
        && left.available == right.available
        && left.readable == right.readable
        && left.writable == right.writable
        && left.unavailableReason == right.unavailableReason
        && left.observationError == right.observationError
        && left.value == right.value
        && left.integerMinimum == right.integerMinimum
        && left.integerMaximum == right.integerMaximum
        && left.integerIncrement == right.integerIncrement
        && left.floatMinimum == right.floatMinimum
        && left.floatMaximum == right.floatMaximum
        && left.floatIncrement == right.floatIncrement
        && left.enumEntries == right.enumEntries
        && left.categoryPath == right.categoryPath
        && left.visibility == right.visibility
        && left.representation == right.representation
        && left.selectorRelations == right.selectorRelations
        && left.producerShared == right.producerShared;
}

bool parseResource(const std::string& schemaText, const std::string& dataText,
    QJsonObject* schema, QJsonObject* data, std::string* error)
{
    QJsonParseError parse{};
    const auto schemaDocument = QJsonDocument::fromJson(QByteArray::fromStdString(schemaText), &parse);
    if (parse.error != QJsonParseError::NoError || !schemaDocument.isObject()) {
        if (error) *error = "The GoPxL resource schema is not a JSON object.";
        return false;
    }
    const auto dataDocument = QJsonDocument::fromJson(QByteArray::fromStdString(dataText), &parse);
    if (parse.error != QJsonParseError::NoError || !dataDocument.isObject()) {
        if (error) *error = "The GoPxL resource data is not a JSON object.";
        return false;
    }
    *schema = schemaDocument.object();
    *data = dataDocument.object();
    return true;
}

} // namespace

std::uint64_t GocatorSourceController::nextInventoryRevisionLocked()
{
    if (_inventoryRevisionExhausted
        || _inventoryRevision == (std::numeric_limits<std::uint64_t>::max)()) {
        _inventoryRevisionExhausted = true;
        _inventoryRevision = 0;
        return 0;
    }
    ++_inventoryRevision;
    return _inventoryRevision;
}

GocatorSourceController::StagedSystemObservation GocatorSourceController::stageSystem(
    const Gocator::SystemState& state, const std::string& connectionId)
{
    StagedSystemObservation staged;
    std::lock_guard<std::mutex> lock(_observationMutex);
    const bool systemChanged = !_lastSystemState
        || _lastSystemState->connectionGeneration != state.connectionGeneration
        || _lastSystemState->running != state.running
        || _lastSystemState->quickEditEnabled != state.quickEditEnabled;
    staged.parameterRevision = _parameterRevision + (systemChanged ? 1 : 0);
    staged.state = state;
    staged.parameters = gocator::systemParameters(state, _parameterIdentity, staged.parameterRevision);
    staged.order.reserve(staged.parameters.size());
    for (auto& parameter : staged.parameters) {
        parameter.target.connectionId = connectionId;
        staged.order.push_back(scopeKey(parameter.target.scope, parameter.target.name));
    }
    // The System parameters are a fixed ordered pair, so only a first observation
    // or an order change is an inventory change. A running or quick-edit value
    // change advances only the shared System descriptor revision.
    const auto committedOrder = _observedOrder.find("System");
    staged.inventoryChanged = committedOrder == _observedOrder.end()
        || committedOrder->second != staged.order;
    return staged;
}

GocatorSourceController::Observation GocatorSourceController::observeAll(bool snapshot)
{
    return observeSelection(true, true, true, nullptr, true, snapshot);
}

GocatorSourceController::Observation GocatorSourceController::observeSelection(
    bool includeSystem, bool includeScanner, bool includeSensor,
    const std::string* expectedConnectionId, bool publish, bool snapshot)
{
    Observation observation;
    {
        std::lock_guard<std::mutex> cycle(_observationCycleMutex);
        if (!_systemConnected || !_systemConnected()) throw std::logic_error("Gocator is disconnected.");

        std::optional<Gocator::SystemState> systemState;
        std::uint64_t generation = 0;
        bool haveGeneration = false;
        if (_lifecycleAvailable && _lifecycle.snapshot) {
            const auto connection = _lifecycle.snapshot();
            if (!connection.opened) throw std::logic_error("Gocator is disconnected.");
            generation = connection.generation;
            haveGeneration = true;
        }
        if (haveGeneration) {
            observation.connectionId = currentConnectionId(generation);
            if (expectedConnectionId && *expectedConnectionId != observation.connectionId) {
                observation.staleConnection = true;
                return observation;
            }
        }
        if (!haveGeneration || includeSystem) {
            systemState = _readSystem();
            if (!haveGeneration) {
                generation = systemState->connectionGeneration;
                haveGeneration = true;
                observation.connectionId = currentConnectionId(generation);
                if (expectedConnectionId && *expectedConnectionId != observation.connectionId) {
                    observation.staleConnection = true;
                    return observation;
                }
            }
        }

        bool connectionReset = false;
        {
            std::lock_guard<std::mutex> lock(_observationMutex);
            if (_lastConnectionId != observation.connectionId) {
                // Revisions belong to one connection generation; a reconnect starts a fresh tree.
                // Committing this invalidation before the reads is safe: the inventory revision
                // advances and the caches restart, so a later read failure cannot resurrect the
                // previous generation under the old revision.
                _observedParameters.clear();
                _observedOrder.clear();
                _publishedParameters.clear();
                _lastSystemState.reset();
                _parameterRevision = 0;
                _lastConnectionId = observation.connectionId;
                connectionReset = true;
                nextInventoryRevisionLocked();
            }
        }

        // Read every selected scope before staging anything. A failure in a later scope throws
        // here and discards the earlier reads, leaving the committed caches and the inventory
        // revision untouched; the retry re-observes the same changes coherently.
        std::vector<gocator::ResourceParameter> scannerParameters;
        std::vector<gocator::ResourceParameter> sensorParameters;
        if (includeScanner && _readResource) {
            scannerParameters = readResource(Gocator::ParameterTarget::Scanner, "Scanner",
                observation.connectionId);
        }
        if (includeSensor && _readResource) {
            sensorParameters = readResource(Gocator::ParameterTarget::Sensor, "Sensor",
                observation.connectionId);
        }

        std::optional<StagedSystemObservation> stagedSystem;
        std::optional<StagedResourceObservation> stagedScanner;
        std::optional<StagedResourceObservation> stagedSensor;
        bool inventoryChanged = false;
        if (includeSystem && systemState) {
            observation.systemState = *systemState;
            stagedSystem = stageSystem(*systemState, observation.connectionId);
            observation.parameters.insert(observation.parameters.end(),
                stagedSystem->parameters.begin(), stagedSystem->parameters.end());
            inventoryChanged = inventoryChanged || stagedSystem->inventoryChanged;
        }
        if (includeScanner && _readResource) {
            stagedScanner = stageResource(std::move(scannerParameters), "Scanner", &observation);
            inventoryChanged = inventoryChanged || stagedScanner->inventoryChanged;
        }
        if (includeSensor && _readResource) {
            stagedSensor = stageResource(std::move(sensorParameters), "Sensor", &observation);
            inventoryChanged = inventoryChanged || stagedSensor->inventoryChanged;
        }

        {
            std::lock_guard<std::mutex> lock(_observationMutex);
            if (stagedSystem) {
                _lastSystemState = stagedSystem->state;
                _parameterRevision = stagedSystem->parameterRevision;
                _observedOrder["System"] = std::move(stagedSystem->order);
            }
            const auto commitResource = [this](StagedResourceObservation& staged,
                const std::string& scope) {
                for (auto& update : staged.updates)
                    _observedParameters[update.first] = std::move(update.second);
                _observedOrder[scope] = std::move(staged.order);
            };
            if (stagedScanner) commitResource(*stagedScanner, "Scanner");
            if (stagedSensor) commitResource(*stagedSensor, "Sensor");
            if (!connectionReset && inventoryChanged) nextInventoryRevisionLocked();
            observation.inventoryRevision = _inventoryRevision;
            if (publish) _lastCatalog = observation.parameters;
        }
        if (publish) {
            // Every completed full observation publishes what changed since the last published
            // catalog, even when it came from inventory, a read or a write readback. A change is
            // therefore never consumed silently by an observation that does not deliver.
            publishDifferencesLocked(observation);
        }
        // The initial snapshot is queued under the same cycle lock as the catalog copy, so no
        // later observation can change the catalog between the snapshot build and its push.
        if (snapshot) _notifications.publishSnapshot(observation.connectionId);
    }
    if (publish || snapshot) _notifications.drain();
    return observation;
}

std::vector<gocator::ResourceParameter> GocatorSourceController::readResource(
    Gocator::ParameterTarget target, const std::string& scope, const std::string& connectionId)
{
    if (!_readResource) return {};

    ResourceSnapshot snapshot;
    std::string readError;
    try {
        snapshot = _readResource(target);
    } catch (const std::exception& error) {
        readError = error.what();
    } catch (...) {
        readError = "Unexpected GoPxL resource observation failure.";
    }

    std::vector<gocator::ResourceParameter> flattened;
    if (readError.empty()) {
        QJsonObject schema;
        QJsonObject data;
        if (parseResource(snapshot.schema, snapshot.data, &schema, &data, &readError)) {
            flattened = gocator::flattenResource(schema, data, scope, connectionId);
        }
    }
    if (!readError.empty()) throw std::runtime_error(readError);
    return flattened;
}

GocatorSourceController::StagedResourceObservation GocatorSourceController::stageResource(
    std::vector<gocator::ResourceParameter> flattened, const std::string& scope,
    Observation* observation)
{
    StagedResourceObservation staged;
    std::lock_guard<std::mutex> lock(_observationMutex);
    staged.order.reserve(flattened.size());
    for (auto& parameter : flattened) {
        const auto key = scopeKey(scope, parameter.descriptor.target.name);
        staged.order.push_back(key);
        const auto committed = _observedParameters.find(key);
        ObservedParameter next = committed != _observedParameters.end()
            ? committed->second : ObservedParameter{};
        // A schema-only change (bounds, enum entries or any other descriptor field) is a leaf
        // change even when the raw value and writability stay the same: a write fenced by the
        // previous revision must not be validated against the new constraints.
        const bool leafChanged = !next.present || next.rawValue != parameter.rawValue
            || next.enumRawValues != parameter.enumRawValues
            || !sameDescriptorExceptRevision(next.descriptor, parameter.descriptor);
        // Only an appearance or an exact-target (including selector) change is an
        // inventory change; every other leaf change advances just this revision.
        const bool targetChanged = !next.present
            || next.descriptor.target.connectionId != parameter.descriptor.target.connectionId
            || next.descriptor.target.scope != parameter.descriptor.target.scope
            || next.descriptor.target.name != parameter.descriptor.target.name
            || next.descriptor.target.selectors != parameter.descriptor.target.selectors;
        if (targetChanged) staged.inventoryChanged = true;
        // A removed leaf keeps its last revision so a reappearance can never reuse an old
        // revision and pass an expectedRevision fence (ABA).
        if (leafChanged) {
            next.revision = next.revision == 0 ? 1 : next.revision + 1;
        }
        next.present = true;
        next.rawValue = parameter.rawValue;
        next.enumRawValues = parameter.enumRawValues;
        next.descriptor = parameter.descriptor;
        next.descriptor.revision = next.revision;
        staged.updates[key] = next;
        if (observation) {
            parameter.descriptor.revision = next.revision;
            observation->parameters.push_back(parameter.descriptor);
            observation->resourceParameters.push_back(parameter);
        }
    }
    std::vector<std::string> seen = staged.order;
    std::sort(seen.begin(), seen.end());
    const auto prefix = scopeKey(scope, {});
    for (const auto& entry : _observedParameters) {
        if (entry.first.compare(0, prefix.size(), prefix) != 0 || !entry.second.present) continue;
        if (std::binary_search(seen.begin(), seen.end(), entry.first)) continue;
        auto& update = staged.updates[entry.first];
        update = entry.second;
        update.present = false;
        staged.inventoryChanged = true;
    }
    // Offset-based continuations slice the observation order, so a pure reorder with unchanged
    // leaves still advances the coherent inventory revision.
    const auto committedOrder = _observedOrder.find(scope);
    if (committedOrder == _observedOrder.end() || committedOrder->second != staged.order)
        staged.inventoryChanged = true;
    return staged;
}

DeviceParameterChange GocatorSourceController::snapshotChange(const std::string& connectionId,
    const std::string& subscriptionId) const
{
    DeviceParameterChange change;
    change.kind = DeviceParameterChangeKind::Snapshot;
    change.connectionId = connectionId;
    change.subscriptionId = subscriptionId;
    std::lock_guard<std::mutex> lock(_observationMutex);
    change.descriptors = _lastCatalog;
    for (const auto& descriptor : change.descriptors)
        change.revision = std::max(change.revision, descriptor.revision);
    return change;
}

void GocatorSourceController::publishDifferencesLocked(const Observation& observation)
{
    std::map<std::string, DeviceParameterDescriptor> current;
    for (const auto& descriptor : observation.parameters) {
        current.insert_or_assign(scopeKey(descriptor.target.scope, descriptor.target.name),
            descriptor);
    }

    if (!_notifications.active()) {
        _publishedParameters = std::move(current);
        return;
    }

    std::vector<DeviceParameterDescriptor> changed;
    std::vector<DeviceParameterTarget> invalidated;
    for (const auto& entry : current) {
        const auto published = _publishedParameters.find(entry.first);
        if (published == _publishedParameters.end()
            || published->second.revision != entry.second.revision)
            changed.push_back(entry.second);
    }
    for (const auto& entry : _publishedParameters) {
        if (!current.count(entry.first)) invalidated.push_back(entry.second.target);
    }
    _publishedParameters = std::move(current);
    if (changed.empty() && invalidated.empty()) return;

    if (changed.size() > deviceParameterDeltaDescriptorLimit
        || invalidated.size() > deviceParameterDeltaInvalidationLimit) {
        // A whole scope can disappear at once; publish a complete snapshot instead of a delta
        // that would exceed the contract bound and terminate the subscription.
        _notifications.publishSnapshot(observation.connectionId);
    } else {
        _notifications.publishDelta(observation.connectionId, changed, invalidated);
    }
}

DeviceParameterResult GocatorSourceController::requestParameterChanges(std::string connectionId,
    std::string subscriptionId, ChangeListener delivery)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (validateDeviceParameterSubscription(connectionId, subscriptionId)
        != DeviceParameterError::None || !delivery) {
        return {DeviceParameterError::InvalidArgument,
            "The Gocator change subscription identity is invalid.",
            DeviceParameterEffect::None, std::nullopt};
    }
    if (!_systemConnected || !_systemConnected())
        return {DeviceParameterError::Disconnected, "Gocator is disconnected.",
            DeviceParameterEffect::None, std::nullopt};
    if (!_lifecycleAvailable || !_lifecycle.snapshot)
        return {DeviceParameterError::Unavailable, "The Gocator session has ended.",
            DeviceParameterEffect::None, std::nullopt};
    const auto snapshot = _lifecycle.snapshot();
    if (!snapshot.opened)
        return {DeviceParameterError::Disconnected, "Gocator is disconnected.",
            DeviceParameterEffect::None, std::nullopt};
    if (currentConnectionId(snapshot.generation) != connectionId)
        return {DeviceParameterError::Conflict,
            "The connection generation changed; observe it again.",
            DeviceParameterEffect::None, std::nullopt};

    const auto admitted = _notifications.add(connectionId, subscriptionId, std::move(delivery));
    if (admitted.error != DeviceParameterError::None) return admitted;
    {
        std::lock_guard<std::mutex> lock(_observationMutex);
        _notificationConnectionId = connectionId;
    }

    {
        std::lock_guard<std::mutex> lock(_observationThreadMutex);
        _observationSnapshotPending = true;
    }
    try {
        startObservationThread();
    } catch (...) {
        _notifications.remove(connectionId, subscriptionId);
        return {DeviceParameterError::BackendFailure,
            "The Gocator observation thread could not start.",
            DeviceParameterEffect::None, std::nullopt};
    }
    return {};
}

DeviceParameterResult GocatorSourceController::releaseParameterChanges(std::string connectionId,
    std::string subscriptionId, ParameterCompletion completion)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!completion)
        return {DeviceParameterError::InvalidArgument, "A completion is required.",
            DeviceParameterEffect::None, std::nullopt};
    const auto removed = _notifications.remove(connectionId, subscriptionId);
    if (removed.error != DeviceParameterError::None) return removed;
    wakeObservationThread();
    try { completion({}); } catch (...) {}
    return {};
}

void GocatorSourceController::startObservationThread()
{
    std::thread previous;
    {
        std::lock_guard<std::mutex> lock(_observationThreadMutex);
        if (_observationRunning) {
            _observationWake.notify_all();
            return;
        }
        // The loop returned but its thread object is still joinable; joining it here, outside the
        // lock, prevents a move-assign onto a joinable std::thread (std::terminate).
        if (_observationThread.joinable()
            && _observationThread.get_id() != std::this_thread::get_id())
            previous = std::move(_observationThread);
        try {
            _observationThread = std::thread([this] { observationLoop(); });
        } catch (...) {
            _observationRunning = false;
            if (previous.joinable()) previous.join();
            throw;
        }
        _observationStop = false;
        _observationRunning = true;
    }
    if (previous.joinable()) previous.join();
}

void GocatorSourceController::wakeObservationThread()
{
    std::lock_guard<std::mutex> lock(_observationThreadMutex);
    _observationWake.notify_all();
}

void GocatorSourceController::stopObservationThread()
{
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(_observationThreadMutex);
        _observationStop = true;
        _observationWake.notify_all();
        if (_observationThread.joinable()
            && _observationThread.get_id() != std::this_thread::get_id())
            worker = std::move(_observationThread);
    }
    if (worker.joinable()) worker.join();
}

void GocatorSourceController::observationLoop()
{
    std::unique_lock<std::mutex> lock(_observationThreadMutex);
    for (;;) {
        if (_observationStop || !_notifications.active()) {
            _observationRunning = false;
            return;
        }
        const bool snapshot = _observationSnapshotPending;
        _observationSnapshotPending = false;
        lock.unlock();
        try {
            observeAll(snapshot);
        } catch (const std::logic_error& error) {
            std::string connection;
            {
                std::lock_guard<std::mutex> observationLock(_observationMutex);
                connection = _lastConnectionId.empty() ? _notificationConnectionId : _lastConnectionId;
            }
            if (!connection.empty()) {
                _notifications.publishTerminal(connection, DeviceParameterError::Disconnected,
                    error.what());
                _notifications.drain();
            }
        } catch (const std::exception& error) {
            std::string connection;
            {
                std::lock_guard<std::mutex> observationLock(_observationMutex);
                connection = _lastConnectionId.empty() ? _notificationConnectionId : _lastConnectionId;
            }
            if (!connection.empty()) {
                // A malformed or failed resource observation is a backend failure, not a loss of
                // the connection generation.
                _notifications.publishTerminal(connection, DeviceParameterError::BackendFailure,
                    error.what());
                _notifications.drain();
            }
        } catch (...) {
            std::string connection;
            {
                std::lock_guard<std::mutex> observationLock(_observationMutex);
                connection = _lastConnectionId.empty() ? _notificationConnectionId : _lastConnectionId;
            }
            if (!connection.empty()) {
                _notifications.publishTerminal(connection, DeviceParameterError::BackendFailure,
                    "The Gocator parameter observation failed.");
                _notifications.drain();
            }
        }
        lock.lock();
        _observationWake.wait_for(lock, _observationInterval, [this] {
            return _observationStop || _observationSnapshotPending;
        });
    }
}
