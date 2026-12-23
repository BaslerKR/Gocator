#include <Playground/DevicePlugin.h>

#include "Gocator.h"
#include "GocatorAnomalyWarnings.h"
#include "GocatorCatalog.h"
#include "GocatorDataSetGraphicsFrameAdapter.h"
#include "GocatorParameterTree.h"

#include <GoPxLSdk/GoDataSet.h>
#include <GoPxLSdk/GoJson.h>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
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
using playground::ParameterLevel;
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

[[nodiscard]] ParameterType parameterType(const gocator::ParameterLeafType type)
{
    switch (type) {
    case gocator::ParameterLeafType::Integer: return ParameterType::Integer;
    case gocator::ParameterLeafType::Real: return ParameterType::Real;
    case gocator::ParameterLeafType::Boolean: return ParameterType::Boolean;
    case gocator::ParameterLeafType::Choice: return ParameterType::Choice;
    case gocator::ParameterLeafType::Text: return ParameterType::Text;
    }
    return ParameterType::Text;
}

[[nodiscard]] ParameterLevel parameterLevel(const gocator::ParameterLeafLevel level)
{
    switch (level) {
    case gocator::ParameterLeafLevel::Advanced: return ParameterLevel::Advanced;
    case gocator::ParameterLeafLevel::Expert: return ParameterLevel::Expert;
    case gocator::ParameterLeafLevel::Hidden: return ParameterLevel::Hidden;
    case gocator::ParameterLeafLevel::Basic: return ParameterLevel::Basic;
    }
    return ParameterLevel::Basic;
}

[[nodiscard]] ParameterValue toParameterValue(const gocator::ParameterLeafValue& value)
{
    return std::visit([](const auto& typed) { return ParameterValue(typed); }, value);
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
    GocatorDevice(playground::DeviceInfo info, std::string targetId)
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
        (void)info;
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
        if (!m_sensor->subscribeToParameterChanges(
                [this](const Gocator::ParameterTarget target) { onResourceChanged(target); },
                [this] { onDisconnected(); }, &subscribeError)) {
            log(LogLevel::Warning,
                "Gocator parameter change notifications are unavailable: " + subscribeError);
        }

        declareScope(Gocator::ParameterTarget::Scanner);
        declareScope(Gocator::ParameterTarget::Sensor);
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

    void start(const CaptureMode mode) override
    {
        if (!m_sensor) throw DeviceError("The Gocator is not open.", DeviceErrorKind::Unavailable);
        m_single.store(mode == CaptureMode::Single, std::memory_order_release);
        m_sequence.store(0, std::memory_order_release);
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
        auto [entry, inserted] = m_dataCache.try_emplace(target);
        if (inserted) {
            try {
                entry->second = GoPxLSdk::GoJson(m_sensor->getParametersData(target));
            } catch (...) {
                entry->second = GoPxLSdk::GoJson();
            }
        }
        return entry->second;
    }

    void declareScope(const Gocator::ParameterTarget target)
    {
        const std::string scope = scopeName(target);
        std::vector<gocator::ParameterLeaf> leaves;
        try {
            const GoPxLSdk::GoJson schema(m_sensor->getParametersSchema(target));
            const GoPxLSdk::GoJson data(m_sensor->getParametersData(target));
            m_dataCache[target] = data;
            leaves = gocator::flattenResource(schema, data);
        } catch (const std::exception& e) {
            log(LogLevel::Warning,
                "Gocator " + scope + " parameters could not be read: " + e.what());
        } catch (...) {
            log(LogLevel::Warning, "Gocator " + scope + " parameters could not be read.");
        }
        m_declaredCounts[scope] = leaves.size();
        for (const auto& leaf : leaves)
            declareLeaf(target, scope, leaf);

        if (leaves.empty() && m_accepting.load(std::memory_order_acquire)) {
            // The first read can fail transiently; retry until the scope appears. Once leaves
            // exist, subscriptions alone drive refreshes and this stops.
            runLater([this, target, scope] {
                if (m_accepting.load(std::memory_order_acquire) && m_declaredCounts[scope] == 0U)
                    declareScope(target);
            }, std::chrono::seconds(1));
        }
    }

    void declareLeaf(const Gocator::ParameterTarget target, const std::string& scope,
                     const gocator::ParameterLeaf& leaf)
    {
        Parameter parameter;
        parameter.name = leaf.path;
        parameter.type = parameterType(leaf.type);
        parameter.displayName = leaf.displayName;
        parameter.description = leaf.description;
        parameter.unit = leaf.unit;
        parameter.group.push_back(scope);
        parameter.group.insert(parameter.group.end(), leaf.group.begin(), leaf.group.end());
        parameter.level = parameterLevel(leaf.level);
        parameter.scope = scope;

        addParameter(parameter,
            [this, target, leaf] {
                ParameterState state;
                state.minimum = leaf.minimum ? std::make_optional(toParameterValue(*leaf.minimum)) : std::nullopt;
                state.maximum = leaf.maximum ? std::make_optional(toParameterValue(*leaf.maximum)) : std::nullopt;
                state.step = leaf.step ? std::make_optional(toParameterValue(*leaf.step)) : std::nullopt;
                state.choices = leaf.choices;
                const auto value = gocator::leafValue(leaf, cachedData(target));
                if (!value) {
                    state.unavailableReason = "The sensor reported no value for this parameter.";
                    return state;
                }
                state.value = toParameterValue(*value);
                state.readable = true;
                // An unrepresentable schema bound refuses the write, as the former
                // controller did, instead of silently dropping the constraint.
                state.writable = !leaf.readOnly && leaf.observationError.empty();
                if (!state.writable && !leaf.observationError.empty())
                    state.unavailableReason = leaf.observationError;
                return state;
            },
            [this, target, leaf](const ParameterValue& value) {
                const gocator::ParameterLeafValue leafValue = value;
                const std::string encoded = gocator::encodeLeafWrite(leaf, leafValue);
                if (encoded.empty())
                    throw DeviceError("The value cannot be encoded for GoPxL.", DeviceErrorKind::InvalidValue);
                const Gocator::ParameterWriteResult result =
                    m_sensor->setParameterValue(target, leaf.path, encoded);
                if (!result.applied) throw writeFailure(result);
                m_dataCache.erase(target);
            });
    }

    void refreshScope(const Gocator::ParameterTarget target)
    {
        // The sensor changed this resource (maybe another client): drop the vendor cache and
        // declare the scope again so appearing and vanishing leaves follow the new schema.
        m_sensor->invalidateParameterCache(target);
        m_dataCache.erase(target);
        removeParameters(scopeName(target));
        declareScope(target);
    }

    void onResourceChanged(const Gocator::ParameterTarget target)
    {
        // Vendor thread, under a vendor lock: only queue the refresh for the device thread.
        if (!m_accepting.load(std::memory_order_acquire)) return;
        if (target == Gocator::ParameterTarget::System) {
            parameterChanged("runningState", "System");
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
        const std::uint64_t sequence = m_sequence.fetch_add(1, std::memory_order_relaxed);
        try {
            auto builder = frameBuilder();
            GocatorFrameAnomalies anomalies;
            GocatorFrameCaptureFacts facts;
            const auto conversion = m_adapter.fillFrame(dataSet, builder, sequence, &anomalies, &facts);
            for (const std::string& text : m_warnings.report(anomalies, m_single.load(std::memory_order_acquire)))
                log(LogLevel::Warning, text);
            if (!conversion.hasParts) {
                frameFailed(emptyDatasetReason(anomalies));
                return;
            }
            deliver(builder.publish());
        } catch (const std::exception& e) {
            frameFailed(std::string("The Gocator dataset could not be converted: ") + e.what());
        } catch (...) {
            frameFailed("The Gocator dataset could not be converted.");
        }
    }

    std::unique_ptr<Gocator> m_sensor;
    std::string m_targetId;
    GocatorDataSetGraphicsFrameAdapter m_adapter;
    gocator_warnings::AnomalyWarnings m_warnings;
    std::atomic<bool> m_accepting{false};
    std::atomic<bool> m_single{false};
    std::atomic<std::uint64_t> m_sequence{0};
    std::atomic<std::uint32_t> m_refreshPending{0};
    bool m_grabbing = false;
    Gocator::CallbackId m_grabCallbackId = 0;
    std::map<Gocator::ParameterTarget, GoPxLSdk::GoJson> m_dataCache;
    std::map<std::string, std::size_t> m_declaredCounts;
};

[[nodiscard]] playground::DeviceInfo toDeviceInfo(const gocator_catalog::CatalogEntry& entry)
{
    playground::DeviceInfo info;
    info.id = entry.id;
    info.name = entry.name;
    info.details = entry.details;
    return info;
}

[[nodiscard]] std::string targetIdOf(const playground::DeviceInfo& info)
{
    for (const auto& [key, value] : info.details)
        if (key == "Address") return value;
    return info.id;
}

class GocatorPlugin final : public playground::DevicePlugin
{
protected:
    std::vector<playground::DeviceInfo> findDevices() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::string error;
        const std::vector<Gocator::DeviceInfo> devices = m_discovery.discoverDevices(&error);
        m_devices = devices;
        if (!error.empty()) searchProblem(error);
        std::vector<playground::DeviceInfo> result;
        for (const auto& entry : gocator_catalog::catalog(devices))
            result.push_back(toDeviceInfo(entry));
        return result;
    }

    std::optional<playground::DeviceInfo> findDevice(const std::string& address) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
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
        Gocator::DeviceInfo device = connected;
        device.address = connected.address;
        const auto entries = gocator_catalog::catalog({device});
        if (entries.empty() || entries.front().targetId != targetId) return std::nullopt;
        return toDeviceInfo(entries.front());
    }

    std::unique_ptr<playground::Device> createDevice(const playground::DeviceInfo& info) override
    {
        return std::make_unique<GocatorDevice>(info, targetIdOf(info));
    }

private:
    Gocator m_discovery;
    std::vector<Gocator::DeviceInfo> m_devices;
    mutable std::mutex m_mutex;
};

} // namespace

PLAYGROUND_DEVICE_PLUGIN(GocatorPlugin)
