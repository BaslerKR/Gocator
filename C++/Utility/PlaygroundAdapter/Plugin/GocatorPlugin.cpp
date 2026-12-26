#include <Playground/DevicePlugin.h>

#include "Gocator.h"
#include "GocatorAnomalyWarnings.h"
#include "GocatorCatalog.h"
#include "GocatorScopeProblem.h"
#include "GocatorDataSetGraphicsFrameAdapter.h"
#include "GocatorParameterTree.h"

#include <GoPxLSdk/GoDataSet.h>
#include <GoPxLSdk/GoJson.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <string>
#include <utility>
#include <vector>

namespace
{

using playground::CaptureMode;
using playground::DeviceError;
using playground::DeviceErrorKind;
using playground::LogLevel;
using playground::Parameter;
using playground::ParameterState;
using playground::ParameterType;
using playground::ParameterValue;

[[nodiscard]] std::string scopeName(const Gocator::ParameterTarget target)
{
    switch (target) {
    case Gocator::ParameterTarget::Scanner: return "Scanner";
    case Gocator::ParameterTarget::Sensor: return "Sensor";
    case Gocator::ParameterTarget::System: return "System";
    }
    return {};
}

/** Maps a refused core write to the failure the SDK reports; an uncertain dispatch stays Failed. */
[[nodiscard]] DeviceError writeFailure(const Gocator::ParameterWriteResult& result)
{
    const std::string message = result.error.empty() ? "GoPxL refused the parameter write." : result.error;
    return DeviceError(message, result.mayHaveApplied ? DeviceErrorKind::Failed : DeviceErrorKind::Unavailable);
}

class GocatorDevice final : public playground::Device
{
public:
    explicit GocatorDevice(std::string targetId)
        : m_targetId(std::move(targetId))
    {
        m_sensor = std::make_unique<Gocator>([this](const gocator::OutputPreparationFailure stage) {
            if (!m_accepting.load(std::memory_order_acquire)) return;
            const char* step = stage == gocator::OutputPreparationFailure::Preparation ? "preparation"
                : stage == gocator::OutputPreparationFailure::Enable ? "enable"
                                                                      : "registration";
            log(LogLevel::Warning,
                std::string("Gocator acquisition output ") + step
                    + " failed; continuing with the existing outputs.");
        });
    }

protected:
    void open() override
    {
        std::string error;
        if (!m_sensor->open(m_targetId, &error))
            throw DeviceError(error.empty() ? "The Gocator could not be opened." : error,
                              DeviceErrorKind::Unavailable);
        m_accepting.store(true, std::memory_order_release);

        declareSystemParameters();

        // Subscribe before declaring: a change during the declarations is then queued as a
        // refresh instead of being missed, and the vendor cache stays current from here on.
        std::string subscribeError;
        const bool subscribed = m_sensor->subscribeToParameterChanges(
                [this](const Gocator::ParameterTarget target) { onResourceChanged(target); },
                [this] { onDisconnected(); }, &subscribeError);
        m_subscriptionError = subscribeError;
        if (!subscribeError.empty()) {
            log(LogLevel::Warning,
                "Gocator parameter change notifications are unavailable for: " + subscribeError);
        } else if (!subscribed) {
            log(LogLevel::Warning, "Gocator parameter change notifications are unavailable.");
        }

        refreshScope(Gocator::ParameterTarget::Scanner);
        refreshScope(Gocator::ParameterTarget::Sensor);
    }

    void close() override
    {
        m_accepting.store(false, std::memory_order_release);
        if (!m_sensor) return;
        if (m_grabbing) {
            try {
                m_sensor->stop();
            } catch (const std::exception& e) {
                log(LogLevel::Warning, std::string("Gocator stop failed while closing: ") + e.what());
            } catch (...) {
                log(LogLevel::Warning, "Gocator stop failed while closing with an unknown error.");
            }
            m_grabbing = false;
        }
        if (m_grabCallbackId != 0) {
            m_sensor->deregisterGrabCallback(m_grabCallbackId);
            m_grabCallbackId = 0;
        }
        m_sensor->unsubscribeFromParameterChanges();
        m_sensor->close(false);
        m_sensor.reset();
        m_dataCache.clear();
    }

    void start(CaptureMode) override
    {
        if (!m_sensor) throw DeviceError("The Gocator is not open.", DeviceErrorKind::Unavailable);
        retrySubscriptions("capture start");
        // Read before the frames arrive; a capture does not change which sensor produces them.
        m_sensorIdentity = m_sensor->sensorIdentity();
        m_grabCallbackId = m_sensor->registerGrabCallback(
            [this](const GoPxLSdk::GoDataSet& dataSet, std::size_t) { onDataSet(dataSet); });
        bool started = false;
        try {
            started = m_sensor->grab();
        } catch (const Gocator::GrabError& e) {
            deregisterGrabCallback();
            throw DeviceError(e.what(), DeviceErrorKind::Failed);
        } catch (const std::exception& e) {
            deregisterGrabCallback();
            throw DeviceError(e.what(), DeviceErrorKind::Failed);
        }
        if (!started) {
            deregisterGrabCallback();
            throw DeviceError(m_sensor->isOpened() ? "Gocator is already grabbing."
                                                   : "Gocator is not connected.",
                              m_sensor->isOpened() ? DeviceErrorKind::Busy : DeviceErrorKind::Unavailable);
        }
        m_grabbing = true;
        parameterChanged("runningState", "System");
        watchCapture(++m_capture, m_datasets.load(std::memory_order_acquire));
    }

    void stop() override
    {
        std::string error;
        if (m_sensor && m_grabbing) {
            try {
                m_sensor->stop();
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = "Gocator stop failed with an unknown error.";
            }
        }
        m_grabbing = false;
        deregisterGrabCallback();
        parameterChanged("runningState", "System");
        if (!error.empty()) throw DeviceError(error, DeviceErrorKind::Failed);
    }

    void beforeReading() override { m_dataCache.clear(); }

private:
    void deregisterGrabCallback()
    {
        if (m_sensor && m_grabCallbackId != 0) {
            m_sensor->deregisterGrabCallback(m_grabCallbackId);
            m_grabCallbackId = 0;
        }
    }

    // Parameters ------------------------------------------------------------------------------

    void declareSystemParameters()
    {
        Parameter running;
        running.name = "runningState";
        running.type = ParameterType::Choice;
        running.displayName = "Running state";
        running.group = {"System"};
        running.scope = "System";
        addParameter(running,
            [this] {
                ParameterState state;
                state.choices = {"ready", "running", "conflict"};
                try {
                    const Gocator::SystemState system = m_sensor->systemState();
                    state.value = std::string(system.running == Gocator::SystemState::Running::Ready ? "ready"
                        : system.running == Gocator::SystemState::Running::Running ? "running" : "conflict");
                    state.readable = true;
                } catch (const std::logic_error& e) {
                    throw DeviceError(e.what(), DeviceErrorKind::Disconnected);
                }
                return state;
            });

        Parameter quick;
        quick.name = "quickEditEnabled";
        quick.type = ParameterType::Boolean;
        quick.displayName = "Quick edit";
        quick.description = "Suppresses recalculation of existing scan data while editing configuration.";
        quick.group = {"System"};
        quick.scope = "System";
        addParameter(quick,
            [this] {
                ParameterState state;
                try {
                    state.value = m_sensor->systemState().quickEditEnabled;
                    state.readable = state.writable = true;
                } catch (const std::logic_error& e) {
                    throw DeviceError(e.what(), DeviceErrorKind::Disconnected);
                }
                return state;
            },
            [this](const ParameterValue& value) {
                const auto* flag = std::get_if<bool>(&value);
                if (!flag) throw DeviceError("Quick edit needs a boolean value.", DeviceErrorKind::InvalidValue);
                try {
                    m_sensor->setQuickEditEnabled(*flag);
                } catch (const Gocator::SystemControlError& e) {
                    throw DeviceError(e.what(),
                                      e.mayHaveApplied ? DeviceErrorKind::Failed : DeviceErrorKind::Unavailable);
                } catch (const std::logic_error& e) {
                    throw DeviceError(e.what(), DeviceErrorKind::Disconnected);
                }
            });
    }

    [[nodiscard]] const GoPxLSdk::GoJson& cachedData(const Gocator::ParameterTarget target)
    {
        const auto found = m_dataCache.find(target);
        if (found != m_dataCache.end()) return found->second;
        std::string error;
        const std::string text = m_sensor->getParametersData(target, &error);
        if (!error.empty())
            throw DeviceError(error, m_sensor->isOpened() ? DeviceErrorKind::Failed : DeviceErrorKind::Disconnected);
        try {
            return m_dataCache.emplace(target, GoPxLSdk::GoJson(text)).first->second;
        } catch (const std::exception& e) {
            throw DeviceError(e.what(), DeviceErrorKind::Failed);
        }
    }

    /** Everything about a leaf that Playground shows as the declaration itself. */
    using LeafSignature = std::tuple<playground::ParameterType, std::string, std::string, std::string,
                                     std::vector<std::string>, playground::ParameterLevel>;

    [[nodiscard]] static LeafSignature signatureOf(const gocator::ParameterLeaf& leaf)
    {
        return {leaf.type, leaf.displayName, leaf.description, leaf.unit, leaf.group, leaf.level};
    }

    [[nodiscard]] const gocator::ParameterLeaf* storedLeaf(const Gocator::ParameterTarget target,
                                                             const std::string& path) const
    {
        const auto scope = m_leaves.find(target);
        if (scope == m_leaves.end()) return nullptr;
        const auto leaf = scope->second.find(path);
        return leaf == scope->second.end() ? nullptr : &leaf->second;
    }

    // Device thread only: retries subscriptions that could not be established at
    // open, and logs only when the set of missing subscriptions changes.
    void retrySubscriptions(const char* occasion)
    {
        if (!m_sensor || !m_accepting.load(std::memory_order_acquire)) return;
        std::string error;
        if (m_sensor->retryParameterSubscriptions(&error)) {
            m_subscriptionError.clear();
            return;
        }
        if (!error.empty() && error != m_subscriptionError) {
            log(LogLevel::Warning,
                std::string("Gocator parameter subscriptions are still unavailable (") + occasion + "): " + error);
            m_subscriptionError = std::move(error);
        }
    }

    /** Reads a scope again in a second as long as it has a problem. */
    void retryProblem(const Gocator::ParameterTarget target)
    {
        if (!m_accepting.load(std::memory_order_acquire) || !m_scopeProblems[target].takeRetry()) return;
        runLater([this, target] {
            if (m_scopeProblems[target].retryDue() && m_accepting.load(std::memory_order_acquire) && m_sensor)
                refreshScope(target);
        }, std::chrono::seconds(1));
    }

    /**
     * Shows in the panel why a scope has no current parameters; an empty @p problem removes the
     * line. Only a new problem is logged, because the scope is read again until it is gone.
     */
    void showScopeProblem(const Gocator::ParameterTarget target, const std::string& problem)
    {
        const bool changed = m_scopeProblems[target].update(problem);
        retryProblem(target);
        if (!changed) return;
        const std::string scope = scopeName(target);
        const std::string id = scope + "Parameters";
        if (problem.empty()) {
            removeStatus(id);
            return;
        }
        playground::DeviceStatus status;
        status.id = id;
        status.label = scope + " parameters";
        status.tone = playground::StatusTone::Attention;
        status.unavailableReason = "The " + scope + " parameters " + problem;
        log(LogLevel::Warning, status.unavailableReason);
        setStatus(std::move(status));
    }

    /**
     * Reads schema and data of one scope and reconciles the declared leaves. When the leaf
     * structure is unchanged, only the stored leaves are replaced (bounds, choices, access)
     * and the change is reported, so the list stays put. Only a structural change removes
     * the scope and declares the current leaves again.
     */
    void refreshScope(const Gocator::ParameterTarget target)
    {
        // Runs on the device thread (directly from open() or via runLater): a resource
        // that could not be subscribed at open may be observable by the next refresh.
        retrySubscriptions("parameter refresh");
        const std::string scope = scopeName(target);
        std::map<std::string, gocator::ParameterLeaf> fresh;
        try {
            m_sensor->invalidateParameterCache(target);
            std::string error;
            const std::string dataText = m_sensor->getParametersData(target, &error);
            if (!error.empty()) throw DeviceError(error, DeviceErrorKind::Failed);
            const GoPxLSdk::GoJson schema(m_sensor->getParametersSchema(target));
            const GoPxLSdk::GoJson data(dataText);
            m_dataCache[target] = data;
            for (const auto& leaf : gocator::flattenResource(schema, data))
                fresh.emplace(leaf.path, leaf);
        } catch (const std::exception& e) {
            showScopeProblem(target, std::string("could not be read: ") + e.what());
            return;
        } catch (...) {
            showScopeProblem(target, "could not be read.");
            return;
        }
        showScopeProblem(target, fresh.empty() ? "are not offered by the sensor. Check that a sensor is "
                                                 "connected to this GoPxL system." : "");

        auto& stored = m_leaves[target];
        if (stored.empty() && fresh.empty()) return;
        bool structureSame = stored.size() == fresh.size();
        if (structureSame) {
            for (const auto& [path, leaf] : fresh) {
                const auto current = stored.find(path);
                if (current == stored.end() || signatureOf(current->second) != signatureOf(leaf)) {
                    structureSame = false;
                    break;
                }
            }
        }
        if (structureSame) {
            stored = std::move(fresh);
            parametersChanged();
            return;
        }

        m_dataCache.erase(target);
        stored = std::move(fresh);
        removeParameters(scope);
        for (const auto& entry : stored)
            declareLeaf(target, scope, entry.first);
    }

    void declareLeaf(const Gocator::ParameterTarget target, const std::string& scope,
                     const std::string& path)
    {
        const gocator::ParameterLeaf* stored = storedLeaf(target, path);
        if (!stored) return;

        Parameter parameter;
        parameter.name = path;
        parameter.type = stored->type;
        parameter.displayName = stored->displayName;
        parameter.description = stored->description;
        parameter.unit = stored->unit;
        parameter.group.push_back(scope);
        parameter.group.insert(parameter.group.end(), stored->group.begin(), stored->group.end());
        parameter.level = stored->level;
        parameter.scope = scope;

        addParameter(parameter,
            [this, target, path] {
                ParameterState state;
                const gocator::ParameterLeaf* leaf = storedLeaf(target, path);
                if (!leaf) {
                    state.unavailableReason = "This parameter is no longer available.";
                    return state;
                }
                state.minimum = leaf->minimum;
                state.maximum = leaf->maximum;
                state.step = leaf->step;
                state.choices = leaf->choices;
                const auto value = gocator::leafValue(*leaf, cachedData(target));
                if (!value) {
                    state.unavailableReason = "The sensor reported no value for this parameter.";
                    return state;
                }
                state.value = *value;
                state.readable = true;
                // An unrepresentable schema bound refuses the write, as the former
                // controller did, instead of silently dropping the constraint.
                state.writable = !leaf->readOnly && leaf->observationError.empty();
                if (!state.writable && !leaf->observationError.empty())
                    state.unavailableReason = leaf->observationError;
                return state;
            },
            [this, target, path](const ParameterValue& value) {
                const gocator::ParameterLeaf* leaf = storedLeaf(target, path);
                if (!leaf)
                    throw DeviceError("This parameter is no longer available.", DeviceErrorKind::NotFound);
                const std::string encoded = gocator::encodeLeafWrite(*leaf, value);
                if (encoded.empty())
                    throw DeviceError("The value cannot be encoded for GoPxL.", DeviceErrorKind::InvalidValue);
                const Gocator::ParameterWriteResult result =
                    m_sensor->setParameterValue(target, path, encoded);
                if (!result.applied) throw writeFailure(result);
                m_dataCache.erase(target);
            });
    }

    void onResourceChanged(const Gocator::ParameterTarget target)
    {
        // Vendor thread, under a vendor lock: only queue the refresh for the device thread.
        if (!m_accepting.load(std::memory_order_acquire)) return;
        if (target == Gocator::ParameterTarget::System) {
            parameterChanged("runningState", "System");
            parameterChanged("quickEditEnabled", "System");
            // A System notification proves the sensor answers; subscriptions still
            // missing (for example Scanner while stopped at open) may work now.
            runLater([this] { retrySubscriptions("system notification"); });
            return;
        }
        const std::uint32_t bit = target == Gocator::ParameterTarget::Scanner ? 1U : 2U;
        if ((m_refreshPending.fetch_or(bit, std::memory_order_acq_rel) & bit) != 0U) return;
        runLater([this, target, bit] {
            m_refreshPending.fetch_and(~bit, std::memory_order_acq_rel);
            if (m_accepting.load(std::memory_order_acquire) && m_sensor) refreshScope(target);
        });
    }

    void onDisconnected()
    {
        if (!m_accepting.load(std::memory_order_acquire)) return;
        deviceLost("The Gocator connection was lost.");
    }

    /**
     * Ends the capture when the sensor stopped by itself: a replay that ended, or a stop by another
     * client. The sensor then sends neither frames nor a disconnect. A frame that arrived since the
     * last look, @p datasets, may be the last of several, so only a quiet sensor counts as stopped.
     */
    void watchCapture(const std::uint64_t capture, const std::uint64_t datasets)
    {
        runLater([this, capture, datasets] {
            if (!m_grabbing || capture != m_capture) return;
            const std::uint64_t arrived = m_datasets.load(std::memory_order_acquire);
            if (arrived == datasets && sensorStopped()) {
                captureFailed("The Gocator stopped capturing.");
                return;
            }
            watchCapture(capture, arrived);
        }, std::chrono::seconds(1));
    }

    [[nodiscard]] bool sensorStopped() const
    {
        try {
            return m_sensor->systemState().running != Gocator::SystemState::Running::Running;
        } catch (...) {
            return false; // onDisconnected() reports a lost connection.
        }
    }

    // Frames ----------------------------------------------------------------------------------

    [[nodiscard]] static std::string emptyDatasetReason(const GocatorFrameAnomalies& anomalies)
    {
        for (std::size_t index = 0; index < anomalies.rangeCount; ++index) {
            const std::string reason = gocator_warnings::rangeReasonText(anomalies.ranges[index].reason);
            if (!reason.empty()) return "The Gocator dataset yielded no frame: " + reason + ".";
        }
        return "The Gocator dataset contained no usable image or range data.";
    }

    void onDataSet(const GoPxLSdk::GoDataSet& dataSet)
    {
        if (!m_accepting.load(std::memory_order_acquire)) return;
        m_datasets.fetch_add(1, std::memory_order_acq_rel);
        try {
            auto builder = frameBuilder();
            GocatorFrameAnomalies anomalies;
            const auto conversion =
                m_adapter.fillFrame(dataSet, builder, &anomalies, nullptr, m_sensorIdentity);
            if (!conversion.hasParts) {
                for (const std::string& text : gocator_warnings::anomalyWarnings(anomalies))
                    log(LogLevel::Warning, text);
                frameFailed(emptyDatasetReason(anomalies));
                return;
            }
            auto published = builder.publish();
            m_adapter.finishFrame(conversion, published ? &published.value() : nullptr,
                published ? GraphicsFrameError::None : published.error(), &anomalies);
            for (const std::string& text : gocator_warnings::anomalyWarnings(anomalies))
                log(LogLevel::Warning, text);
            deliver(std::move(published));
        } catch (const std::exception& e) {
            frameFailed(std::string("The Gocator dataset could not be converted: ") + e.what());
        } catch (...) {
            frameFailed("The Gocator dataset could not be converted.");
        }
    }

    std::unique_ptr<Gocator> m_sensor;
    std::string m_targetId;
    GocatorDataSetGraphicsFrameAdapter m_adapter;
    /** Written by start() while nothing is received, read by the receive thread. */
    gocator::SensorIdentity m_sensorIdentity;
    std::atomic<bool> m_accepting{false};
    std::atomic<std::uint32_t> m_refreshPending{0};
    std::atomic<std::uint64_t> m_datasets{0};
    /** Last reported subscription failure text; device thread only. */
    std::string m_subscriptionError;
    /** Why a scope has no current parameters, as shown in the panel; device thread only. */
    std::map<Gocator::ParameterTarget, GocatorScopeProblem> m_scopeProblems;
    std::uint64_t m_capture = 0;
    bool m_grabbing = false;
    Gocator::CallbackId m_grabCallbackId = 0;
    std::map<Gocator::ParameterTarget, GoPxLSdk::GoJson> m_dataCache;
    /** Declared leaves per scope by parameter name; read/write lambdas look their leaf up here. */
    std::map<Gocator::ParameterTarget, std::map<std::string, gocator::ParameterLeaf>> m_leaves;
};

class GocatorPlugin final : public playground::DevicePlugin
{
public:
    GocatorPlugin()
    {
        Gocator::setLog([this](const std::string& message, const bool warning) {
            log(warning ? LogLevel::Warning : LogLevel::Info, message);
        });
    }

    ~GocatorPlugin() override { Gocator::setLog({}); }

protected:
    std::vector<playground::DeviceInfo> findDevices() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::string error = search();
        if (!error.empty()) searchProblem(error);
        return gocator_catalog::catalog(m_devices);
    }

    std::optional<playground::DeviceInfo> findDevice(const std::string& address) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool searched = gocator::needsSearch(m_devices, address);
        if (searched) searchFor(address);
        Gocator probe;
        probe.setCachedDevices(m_devices);
        std::string error;
        if (!probe.open(address, &error)) {
            log(LogLevel::Warning,
                "No Gocator sensor at \"" + address + "\""
                + (error.empty() ? std::string{} : ": " + error));
            return std::nullopt;
        }
        const Gocator::DeviceInfo connected = probe.getConnectedDeviceInfo();
        const std::string targetId = gocator::targetIdForEndpoint(connected.address, connected.controlPort);
        probe.close(false);
        if (connected.address.empty()) return std::nullopt;
        // A connection reports its sensor differently from a search, and a device has one id. The
        // connection describes only a device that no search reaches, for example behind a router.
        if (const auto known = gocator_catalog::announcedEntry(m_devices, targetId)) return known;
        if (!searched) {
            searchFor(address);
            if (const auto found = gocator_catalog::announcedEntry(m_devices, targetId)) return found;
        }
        return gocator_catalog::announcedEntry({connected}, targetId);
    }

    std::unique_ptr<playground::Device> createDevice(const playground::DeviceInfo& info) override
    {
        const std::string target = gocator_catalog::connectTarget(info);
        if (target.empty())
            throw DeviceError("The Gocator device \"" + info.id + "\" has no address; search again.",
                              DeviceErrorKind::NotFound);
        return std::make_unique<GocatorDevice>(target);
    }

private:
    /** Searches for one address; a failed search still leaves the connection to try. Needs m_mutex. */
    void searchFor(const std::string& address)
    {
        const std::string error = search();
        if (!error.empty())
            log(LogLevel::Warning, "The search for the Gocator at \"" + address + "\" failed: " + error);
    }

    /** Searches the network again and returns what went wrong, or an empty text. Needs m_mutex. */
    std::string search()
    {
        std::string error;
        m_devices = m_discovery.discoverDevices(&error);
        return error;
    }

    Gocator m_discovery;
    std::vector<Gocator::DeviceInfo> m_devices;
    std::mutex m_mutex;
};

} // namespace

PLAYGROUND_DEVICE_PLUGIN(GocatorPlugin)
