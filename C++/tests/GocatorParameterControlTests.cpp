#include <QtTest/QtTest>
#include "Utility/PlaygroundAdapter/Source/GocatorSourceController.h"
#include "Utility/PlaygroundAdapter/Source/GocatorParameterNotifications.h"
#include "Utility/PlaygroundAdapter/GocatorDataSetGraphicsFrameAdapter.h"
#include "DeviceRuntime/Contract/DeviceCapabilityCatalog.h"
#include "DeviceRuntime/Contract/DeviceParameterQuery.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <atomic>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

class GocatorParameterControlTests : public QObject {
    Q_OBJECT
private slots:
    void mapsAndSamplesRangeRejections();
    void sdkSystemWorkflow();
    void resourceTreeStructure();
    void resourceWriteUsesObservationsAndReadback();
    void resourceIntegerDecoding_data();
    void resourceIntegerDecoding();
    void refusedResourceWriteKeepsSdkReason();
    void preservesAcknowledgedEffectWhenReadbackFails();
    void disconnectDuringReadbackKeepsDisconnectedAndEffect();
    void unsupportedAndDisconnectedHaveNoEffects();
    void failedSdkDispatchHasUnknownEffect();
    void writeWhileRunningFollowsSensorResult();
    void busyAdmissionAndTeardownDrain();
    void subscriptionSnapshotAndDelta();
    void otherObservationsPublishExternalChanges();
    void subscriptionReobservesWritability();
    void resourceReadFailureIsReported();
    void removedLeafRevisionStaysMonotonic();
    void changeQueueOverflowBecomesResyncSnapshot();
    void deliveryKeepsSequenceOrderAcrossThreads();
    void releaseStopsDelivery();
    void parameterQueryCapabilityAndAdmission();
    void parameterQueryScopedFiltersAvoidUnrelatedScans();
    void parameterQueryPaginationAndFreshContinuation();
    void parameterQueryValueChangeAndRemovedLeaf();
    void parameterQueryReconnectAndOffsetRefusal();
    void parameterQueryPreservesControlAndCopiesPage();
    void parameterQueryTeardownDrains();
    void parameterQueryContinuationOffsetBoundary();
    void parameterQueryRevisionExhaustionFailsClosed();
    void parameterQuerySchemaOnlyChangeAdvancesRevisions();
    void parameterQuerySensorFailureDiscardsStagedChanges();
};

namespace {
template<class Result, class Request>
Result awaitResult(GocatorSourceController& controller, Request request)
{
    auto promise = std::make_shared<std::promise<Result>>();
    auto future = promise->get_future();
    const auto admission = request([promise](Result result) { promise->set_value(std::move(result)); });
    if (admission.error != DeviceParameterError::None) throw std::runtime_error("Unexpected admission refusal");
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        throw std::runtime_error("Missing parameter completion");
    auto result = future.get();
    // Completion runs before the busy flag is released; destruction drains the same worker.
    Q_UNUSED(controller);
    return result;
}

const DeviceParameterDescriptor* find(const std::vector<DeviceParameterDescriptor>& parameters,
    const std::string& scope, const std::string& name)
{
    for (const auto& parameter : parameters)
        if (parameter.target.scope == scope && parameter.target.name == name) return &parameter;
    return nullptr;
}
} // namespace

/** @brief Copies a GoPxL resource pair and records every explicit write. */
struct ResourceFake {
    ResourceFake()
    {
        const QJsonObject scanFields{
            {"scanMode", QJsonObject{{"type", "integer"}, {"title", "Scan mode"},
                {"enum", QJsonArray{2, 3}}, {"enumText", QJsonArray{"Profile", "Surface"}}}},
            {"scanLengthMm", QJsonObject{{"type", "number"}, {"title", "Scan length"},
                {"unit", "mm"}, {"minimum", 1}, {"maximum", 1000}}},
            {"intensityEnabled", QJsonObject{{"type", "boolean"}, {"title", "Intensity"}}}};
        const QJsonObject scannerFields{
            {"scanModeSettings", QJsonObject{{"type", "object"}, {"title", "Scan mode settings"},
                {"properties", scanFields}}},
            {"name", QJsonObject{{"type", "string"}, {"title", "Name"}, {"readOnly", true}}},
            {"mode", QJsonObject{{"type", "integer"}, {"title", "Mode"}, {"readOnly", true}}}};
        scannerSchema = QJsonObject{{"type", "object"}, {"properties", QJsonObject{
            {"parameters", QJsonObject{{"type", "object"}, {"properties", scannerFields}}}}}};
        scannerData = QJsonObject{{"parameters", QJsonObject{
            {"scanModeSettings", QJsonObject{{"scanMode", 2}, {"scanLengthMm", 20.0},
                {"intensityEnabled", true}}},
            {"name", "scanner-0"}, {"mode", 7}}}};

        const QJsonObject exposureFields{
            {"exposureMode", QJsonObject{{"type", "integer"}, {"title", "Exposure mode"}}},
            {"singleExposure", QJsonObject{{"type", "integer"}, {"title", "Exposure"},
                {"unit", "us"}, {"minimum", 10}, {"maximum", 100000}}}};
        sensorSchema = QJsonObject{{"type", "object"}, {"properties", QJsonObject{
            {"parameters", QJsonObject{{"type", "object"}, {"properties", QJsonObject{
                {"exposureSettings", QJsonObject{{"type", "object"}, {"title", "Exposure"},
                    {"properties", exposureFields}}}}}}}}}};
        sensorData = QJsonObject{{"parameters", QJsonObject{
            {"exposureSettings", QJsonObject{{"exposureMode", 0}, {"singleExposure", 1000}}}}}};
    }

    std::mutex mutex;
    QJsonObject scannerSchema;
    QJsonObject scannerData;
    QJsonObject sensorSchema;
    QJsonObject sensorData;
    std::vector<std::string> writes;
    bool failReads = false;
    bool failSensorReads = false;
    bool failReadsAfterWrite = false;
    int scannerReads = 0;
    int sensorReads = 0;
    Gocator::ParameterWriteResult nextWrite{true, false, {}};
    std::function<void(const std::string&, const std::string&)> afterWrite;

    GocatorSourceController::ResourceSnapshot read(Gocator::ParameterTarget target)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (target == Gocator::ParameterTarget::Scanner) ++scannerReads;
        else ++sensorReads;
        if (failReads) throw std::runtime_error("fake resource read failure");
        if (failSensorReads && target == Gocator::ParameterTarget::Sensor)
            throw std::runtime_error("fake sensor read failure");
        const auto schema = target == Gocator::ParameterTarget::Scanner ? scannerSchema : sensorSchema;
        const auto data = target == Gocator::ParameterTarget::Scanner ? scannerData : sensorData;
        return {QJsonDocument(schema).toJson(QJsonDocument::Compact).toStdString(),
            QJsonDocument(data).toJson(QJsonDocument::Compact).toStdString()};
    }
};

struct GocatorParameterTestAccess {
    static bool beginRangeRun(GocatorSourceController& controller, bool single)
    {
        controller._lifecycle.grab = [](std::size_t) { return true; };
        controller._singleInFlight.store(single, std::memory_order_relaxed);
        return controller.beginGrab(single ? 1U : 0U);
    }

    static void rejectRange(GocatorSourceController& controller, const GocatorRangeRejection& evidence,
                            std::size_t sequence)
    {
        controller.reportRangeRejection(evidence, sequence);
    }

    static void waitParameterWork(GocatorSourceController& controller)
    {
        controller._parameterWork.waitForFinished();
    }

    static void bind(GocatorSourceController& controller, ResourceFake& fake)
    {
        controller._systemConnected = [] { return true; };
        controller._readSystem = [] {
            return Gocator::SystemState{3, Gocator::SystemState::Running::Ready, false};
        };
        controller._readResource = [&fake](Gocator::ParameterTarget target) { return fake.read(target); };
        controller._writeParameter = [&fake](Gocator::ParameterTarget, const std::string& path,
            const std::string& value) {
            std::lock_guard<std::mutex> lock(fake.mutex);
            fake.writes.push_back(path + "=" + value);
            const auto result = fake.nextWrite;
            if (result.applied && fake.afterWrite) fake.afterWrite(path, value);
            if (fake.failReadsAfterWrite) fake.failReads = true;
            return result;
        };
        controller._lifecycleAvailable = true;
        controller._lifecycle.snapshot = [] {
            return Gocator::ConnectionSnapshot{true, 3, "10.0.0.5", "10.0.0.5"};
        };
    }
};

void bindResourceFake(GocatorSourceController& controller, ResourceFake& fake)
{
    GocatorParameterTestAccess::bind(controller, fake);
}

DeviceParameterQueryPage awaitPage(GocatorSourceController& controller,
    DeviceParameterQueryFilter filter,
    std::optional<DeviceParameterQueryContinuation> continuation = std::nullopt)
{
    auto promise = std::make_shared<std::promise<DeviceParameterQueryPage>>();
    auto future = promise->get_future();
    const auto admission = controller.requestParameterPage(filter, continuation,
        [promise](DeviceParameterQueryPage page) { promise->set_value(std::move(page)); });
    if (admission.error != DeviceParameterError::None
        || admission.effect != DeviceParameterEffect::None || admission.descriptor) {
        throw std::runtime_error("Unexpected query admission refusal: " + admission.message);
    }
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        throw std::runtime_error("Missing parameter query completion");
    auto page = future.get();
    GocatorParameterTestAccess::waitParameterWork(controller);
    return page;
}

void setLargeScanner(ResourceFake& fake, const int count)
{
    QJsonObject fields;
    QJsonObject values;
    for (int index = 0; index < count; ++index) {
        const auto name = QStringLiteral("field%1").arg(index, 3, 10, QLatin1Char('0'));
        fields.insert(name, QJsonObject{{"type", "integer"}, {"title", name}});
        values.insert(name, index);
    }
    fake.scannerSchema = QJsonObject{{"type", "object"}, {"properties", QJsonObject{
        {"parameters", QJsonObject{{"type", "object"}, {"properties", fields}}}}}};
    fake.scannerData = QJsonObject{{"parameters", values}};
}

void setLargeScannerValue(ResourceFake& fake, const QString& name, const int value)
{
    auto parameters = fake.scannerData["parameters"].toObject();
    parameters.insert(name, value);
    fake.scannerData["parameters"] = parameters;
}

void removeLargeScannerField(ResourceFake& fake, const QString& name)
{
    auto properties = fake.scannerSchema["properties"].toObject();
    auto parameters = properties["parameters"].toObject();
    auto fields = parameters["properties"].toObject();
    fields.remove(name);
    parameters["properties"] = fields;
    properties["parameters"] = parameters;
    fake.scannerSchema["properties"] = properties;
    auto values = fake.scannerData["parameters"].toObject();
    values.remove(name);
    fake.scannerData["parameters"] = values;
}

void GocatorParameterControlTests::sdkSystemWorkflow()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    GocatorSourceController controller(nullptr);
    Gocator::SystemState state{7, Gocator::SystemState::Running::Running, false};
    int writes = 0;
    controller._systemConnected = [] { return true; };
    controller._readSystem = [&] { return state; };
    controller._writeQuickEdit = [&](bool enabled, std::optional<Gocator::SystemState> expected) {
        if (!expected || expected->connectionGeneration != state.connectionGeneration
            || expected->quickEditEnabled != state.quickEditEnabled) throw std::logic_error("changed");
        ++writes;
        state.quickEditEnabled = enabled;
    };
    QVERIFY(qobject_cast<IDeviceParameterControl*>(&controller));
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(inventory.result.error, Error::None);
    QCOMPARE(inventory.parameters.size(), std::size_t{2});
    const auto running = inventory.parameters[0];
    const auto quick = inventory.parameters[1];
    QCOMPARE(running.target.scope, std::string("System"));
    QCOMPARE(std::get<std::string>(*running.value), std::string("running"));
    QVERIFY(!running.writable);
    QCOMPARE(quick.target.name, std::string("quickEditEnabled"));
    QCOMPARE(quick.kind, DeviceParameterKind::Boolean);
    QVERIFY(!std::get<bool>(*quick.value));

    const auto write = [&](const DeviceParameterDescriptor& parameter, DeviceParameterValue value,
                           std::optional<std::uint64_t> revision) {
        auto result = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
            return controller.requestWriteParameter(parameter.target, value, revision, done);
        });
        controller._parameterWork.waitForFinished();
        return result;
    };
    QCOMPARE(write(running, true, {}).error, Error::ReadOnly);
    QCOMPARE(write(quick, std::string("true"), {}).error, Error::InvalidArgument);
    QCOMPARE(write(quick, true, quick.revision + 1).error, Error::Conflict);
    QCOMPARE(writes, 0);
    auto changed = write(quick, true, quick.revision);
    QCOMPARE(changed.error, Error::None);
    QCOMPARE(changed.effect, Effect::Applied);
    QVERIFY(changed.descriptor);
    QVERIFY(std::get<bool>(*changed.descriptor->value));
    QVERIFY(changed.descriptor->revision > quick.revision);
    QCOMPARE(writes, 1);
    QCOMPARE(write(quick, false, quick.revision).error, Error::Conflict);
    ++state.connectionGeneration;
    QCOMPARE(write(*changed.descriptor, false, {}).error, Error::Conflict);
    QCOMPARE(writes, 1);
}

void GocatorParameterControlTests::resourceTreeStructure()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);

    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(inventory.result.error, Error::None);
    QCOMPARE(inventory.parameters.size(), std::size_t{9});
    QCOMPARE(inventory.parameters[0].target.scope, std::string("System"));
    QCOMPARE(inventory.parameters[1].target.scope, std::string("System"));

    const auto* scanMode = find(inventory.parameters, "Scanner", "/parameters/scanModeSettings/scanMode");
    const auto* scanLength = find(inventory.parameters, "Scanner", "/parameters/scanModeSettings/scanLengthMm");
    const auto* name = find(inventory.parameters, "Scanner", "/parameters/name");
    const auto* exposure = find(inventory.parameters, "Sensor", "/parameters/exposureSettings/singleExposure");
    QVERIFY(scanMode);
    QVERIFY(scanLength);
    QVERIFY(name);
    QVERIFY(exposure);
    QCOMPARE(scanMode->kind, DeviceParameterKind::Enumeration);
    QCOMPARE(scanMode->representation, DeviceParameterRepresentation::Choice);
    QVERIFY(scanMode->enumEntries == (std::vector<std::string>{"Profile", "Surface"}));
    QCOMPARE(std::get<std::string>(*scanMode->value), std::string("Profile"));
    QVERIFY(scanMode->categoryPath == std::vector<std::string>({"Scan mode settings"}));
    QVERIFY(scanMode->writable);
    QCOMPARE(scanLength->kind, DeviceParameterKind::Float);
    QCOMPARE(scanLength->representation, DeviceParameterRepresentation::Number);
    QCOMPARE(scanLength->unit, std::string("mm"));
    QVERIFY(scanLength->floatMinimum && *scanLength->floatMinimum == 1.0);
    QVERIFY(scanLength->floatMaximum && *scanLength->floatMaximum == 1000.0);
    QCOMPARE(name->kind, DeviceParameterKind::String);
    QVERIFY(!name->writable);
    QCOMPARE(exposure->kind, DeviceParameterKind::Integer);
    QVERIFY(exposure->categoryPath == std::vector<std::string>({"Exposure"}));
    QVERIFY(scanMode->revision > 0);
}

void GocatorParameterControlTests::resourceWriteUsesObservationsAndReadback()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    fake.afterWrite = [&fake](const std::string& path, const std::string& value) {
        if (path != "/parameters/scanModeSettings/scanMode") return;
        auto parameters = fake.scannerData["parameters"].toObject();
        auto settings = parameters["scanModeSettings"].toObject();
        settings["scanMode"] = std::stoi(value);
        parameters["scanModeSettings"] = settings;
        fake.scannerData["parameters"] = parameters;
    };

    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto* scanMode = find(inventory.parameters, "Scanner", "/parameters/scanModeSettings/scanMode");
    QVERIFY(scanMode);
    auto result = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(scanMode->target, std::string("Surface"),
            scanMode->revision, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(result.error, Error::None);
    QCOMPARE(result.effect, Effect::Applied);
    QVERIFY(result.descriptor);
    QCOMPARE(std::get<std::string>(*result.descriptor->value), std::string("Surface"));
    QVERIFY(result.descriptor->revision > scanMode->revision);
    QCOMPARE(fake.writes.size(), std::size_t{1});
    QCOMPARE(fake.writes.front(), std::string("/parameters/scanModeSettings/scanMode=3"));
}

struct IntegerResourceCase {
    QJsonObject constraints;
    QJsonValue current;
    std::optional<std::int64_t> minimum, maximum, increment, value;
    std::vector<std::int64_t> refused;
    std::int64_t writeValue;
    DeviceParameterError writeError = DeviceParameterError::None;
};

Q_DECLARE_METATYPE(IntegerResourceCase)

void GocatorParameterControlTests::resourceIntegerDecoding_data()
{
    QTest::addColumn<IntegerResourceCase>("test");
    constexpr qint64 beyondDouble = (qint64{1} << 53) + 1;
    constexpr auto lowest = std::numeric_limits<qint64>::min();
    constexpr auto highest = std::numeric_limits<qint64>::max();
    const auto exact = [](const char* name, qint64 minimum, qint64 maximum, qint64 increment,
                          qint64 writeValue, std::vector<std::int64_t> refused) {
        QTest::newRow(name) << IntegerResourceCase{
            {{"minimum", minimum}, {"maximum", maximum}, {"multipleOf", increment}},
            minimum, minimum, maximum, increment, minimum, std::move(refused), writeValue};
    };
    exact("odd-bounds-and-grid", beyondDouble, beyondDouble + 4, 2, beyondDouble + 4,
        {beyondDouble - 1, beyondDouble + 1, beyondDouble + 6});
    exact("signed-endpoints", lowest, highest, 1, highest, {});
    exact("wide-increment", 0, qint64{1} << 54, beyondDouble, beyondDouble, {beyondDouble - 1});
    exact("adjacent-large-values", beyondDouble - 1, beyondDouble + 1, 1, beyondDouble, {});

    QTest::newRow("fractional-inputs-retain-truncation") << IntegerResourceCase{
        {{"minimum", -5.75}, {"maximum", 9.75}, {"multipleOf", 2.75}}, 1.75,
        -5, 9, 2, 1, {8}, 7};
    QTest::newRow("string-value-and-non-numeric-bound") << IntegerResourceCase{
        {{"maximum", "0"}}, QStringLiteral("9223372036854775807"),
        {}, {}, {}, highest, {}, lowest};
    QTest::newRow("out-of-range-value-is-unobserved") << IntegerResourceCase{
        {}, 0x1p63, {}, {}, {}, {}, {}, 10};

    using Error = DeviceParameterError;
    QTest::newRow("out-of-range-minimum-refuses-write") << IntegerResourceCase{
        {{"minimum", -0x1p64}}, 1, {}, {}, {}, 1, {}, 10, Error::BackendFailure};
    QTest::newRow("out-of-range-maximum-refuses-write") << IntegerResourceCase{
        {{"maximum", 0x1p63}}, 1, {}, {}, {}, 1, {}, 10, Error::BackendFailure};
    QTest::newRow("out-of-range-increment-refuses-write") << IntegerResourceCase{
        {{"multipleOf", 0x1p63}}, 1, {}, {}, {}, 1, {}, 10, Error::BackendFailure};
}

void GocatorParameterControlTests::resourceIntegerDecoding()
{
    QFETCH(IntegerResourceCase, test);
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;

    auto schema = test.constraints;
    schema.insert("type", "integer");
    ResourceFake fake;
    fake.scannerSchema = QJsonObject{{"properties", QJsonObject{{"position", schema}}}};
    fake.scannerData = QJsonObject{{"position", test.current}};
    fake.afterWrite = [&fake](const std::string& path, const std::string& value) {
        if (path == "/position")
            fake.scannerData["position"] = QJsonValue(std::stoll(value));
    };
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);

    const auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(inventory.result.error, Error::None);
    const auto* parameter = find(inventory.parameters, "Scanner", "/position");
    QVERIFY(parameter);
    QCOMPARE(parameter->kind, DeviceParameterKind::Integer);
    QCOMPARE(parameter->integerMinimum, test.minimum);
    QCOMPARE(parameter->integerMaximum, test.maximum);
    QCOMPARE(parameter->integerIncrement, test.increment);
    const auto integerValue = [](const DeviceParameterDescriptor& observed)
        -> std::optional<std::int64_t> {
        if (!observed.value) return {};
        return std::get<std::int64_t>(*observed.value);
    };
    QCOMPARE(integerValue(*parameter), test.value);

    const auto readback = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestReadParameter(parameter->target, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(readback.error, Error::None);
    QVERIFY(readback.descriptor);
    QCOMPARE(readback.descriptor->revision, parameter->revision);
    QCOMPARE(integerValue(*readback.descriptor), test.value);

    const auto write = [&](std::int64_t value) {
        auto result = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
            return controller.requestWriteParameter(parameter->target, value, parameter->revision, done);
        });
        controller._parameterWork.waitForFinished();
        return result;
    };
    for (const auto invalid : test.refused) {
        const auto result = write(invalid);
        QCOMPARE(result.error, Error::InvalidArgument);
        QCOMPARE(result.effect, Effect::None);
        QVERIFY(fake.writes.empty());
    }

    const auto written = write(test.writeValue);
    if (test.writeError != Error::None) {
        QVERIFY(fake.writes.empty());
        QCOMPARE(written.error, test.writeError);
        QCOMPARE(written.effect, Effect::None);
        QVERIFY(!parameter->observationError.empty());
        return;
    }
    QVERIFY(parameter->observationError.empty());
    QCOMPARE(written.error, Error::None);
    QCOMPARE(written.effect, Effect::Applied);
    QCOMPARE(fake.writes.size(), std::size_t{1});
    QCOMPARE(fake.writes.front(), "/position=" + std::to_string(test.writeValue));
    QVERIFY(written.descriptor);
    QCOMPARE(integerValue(*written.descriptor), std::optional<std::int64_t>(test.writeValue));
    QVERIFY(written.descriptor->revision > parameter->revision);
}

void GocatorParameterControlTests::refusedResourceWriteKeepsSdkReason()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    fake.nextWrite = {false, false, "GoPxL refused /parameters/scanModeSettings/scanMode while running"};

    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto* scanMode = find(inventory.parameters, "Scanner", "/parameters/scanModeSettings/scanMode");
    QVERIFY(scanMode);
    auto refused = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(scanMode->target, std::string("Surface"), {}, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(refused.error, Error::BackendFailure);
    QCOMPARE(refused.effect, Effect::None);
    QVERIFY(QString::fromStdString(refused.message).contains(
        QStringLiteral("GoPxL refused /parameters/scanModeSettings/scanMode while running")));
    QVERIFY(refused.descriptor);

    fake.nextWrite = {false, true, "GoPxL write reply lost"};
    auto unknown = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(scanMode->target, std::string("Surface"), {}, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(unknown.error, Error::BackendFailure);
    QCOMPARE(unknown.effect, Effect::Unknown);
    QVERIFY(QString::fromStdString(unknown.message).contains(QStringLiteral("GoPxL write reply lost")));

    // A readback failure must not replace the SDK refusal reason.
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        fake.failReads = false;
        fake.failReadsAfterWrite = true;
        fake.nextWrite = {false, false, "GoPxL refused the scan mode"};
    }
    auto refusedWithFailedReadback = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(scanMode->target, std::string("Surface"), {}, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(refusedWithFailedReadback.error, Error::BackendFailure);
    QCOMPARE(refusedWithFailedReadback.effect, Effect::None);
    QVERIFY(QString::fromStdString(refusedWithFailedReadback.message).contains(
        QStringLiteral("GoPxL refused the scan mode")));
}

void GocatorParameterControlTests::preservesAcknowledgedEffectWhenReadbackFails()
{
    GocatorSourceController controller(nullptr);
    Gocator::SystemState state{1, Gocator::SystemState::Running::Ready, false};
    bool failRead = false;
    controller._systemConnected = [] { return true; };
    controller._readSystem = [&] {
        if (failRead) throw std::runtime_error("SDK readback failed");
        return state;
    };
    controller._writeQuickEdit = [&](bool enabled, auto) { state.quickEditEnabled = enabled; failRead = true; };
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto quick = inventory.parameters[1];
    auto result = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(quick.target, true, quick.revision, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(result.error, DeviceParameterError::BackendFailure);
    QCOMPARE(result.effect, DeviceParameterEffect::Applied);
    QVERIFY(!result.descriptor);
    QVERIFY(state.quickEditEnabled);
}

void GocatorParameterControlTests::disconnectDuringReadbackKeepsDisconnectedAndEffect()
{
    GocatorSourceController controller(nullptr);
    Gocator::SystemState state{1, Gocator::SystemState::Running::Ready, false};
    bool connected = true;
    controller._systemConnected = [&] { return connected; };
    controller._readSystem = [&] {
        if (!connected) throw std::logic_error("Gocator is disconnected.");
        return state;
    };
    controller._writeQuickEdit = [&](bool enabled, auto) {
        state.quickEditEnabled = enabled;
        connected = false;
    };
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    auto result = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(inventory.parameters[1].target, true, {}, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(result.error, DeviceParameterError::Disconnected);
    QCOMPARE(result.effect, DeviceParameterEffect::Applied);
    QVERIFY(!result.descriptor);
}

void GocatorParameterControlTests::unsupportedAndDisconnectedHaveNoEffects()
{
    Gocator device;
    GocatorSourceController controller(&device);
    int completions = 0;
    auto done = [&](auto) { ++completions; };
    QCOMPARE(controller.requestParameters(done).error, DeviceParameterError::Disconnected);
    QCOMPARE(controller.requestReadParameter({"id", "Interface", "value", {}}, done).error,
        DeviceParameterError::Unsupported);
    QCOMPARE(controller.requestExecuteParameter({"id", "System", "TriggerSoftware", {}}, {}, done).error,
        DeviceParameterError::Unsupported);
    QCOMPARE(completions, 0);
}

void GocatorParameterControlTests::failedSdkDispatchHasUnknownEffect()
{
    GocatorSourceController controller(nullptr);
    controller._systemConnected = [] { return true; };
    controller._readSystem = [] { return Gocator::SystemState{1, Gocator::SystemState::Running::Ready, false}; };
    controller._writeQuickEdit = [](bool, auto) { throw std::runtime_error("SDK reply lost"); };
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    auto result = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(inventory.parameters[1].target, true, {}, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(result.error, DeviceParameterError::BackendFailure);
    QCOMPARE(result.effect, DeviceParameterEffect::Unknown);
    QVERIFY(!result.descriptor);
}

void GocatorParameterControlTests::writeWhileRunningFollowsSensorResult()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    GocatorSourceController controller(nullptr);
    Gocator::SystemState state{5, Gocator::SystemState::Running::Running, false};
    int writes = 0;
    controller._systemConnected = [] { return true; };
    controller._readSystem = [&] { return state; };
    controller._writeQuickEdit = [&](bool enabled, auto) {
        ++writes;
        state.quickEditEnabled = enabled;
    };

    // The controller has no blanket "grabbing" refusal: a running sensor that accepts the write
    // reports Applied. The fake SDK is the only authority here.
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto quick = inventory.parameters[1];
    auto accepted = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(quick.target, true, quick.revision, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(accepted.error, Error::None);
    QCOMPARE(accepted.effect, Effect::Applied);
    QCOMPARE(writes, 1);

    // When GoSystem/GoPxL refuses the same write while running, its reason reaches the caller
    // unchanged and no effect is claimed.
    controller._writeQuickEdit = [&](bool, auto) {
        ++writes;
        throw Gocator::SystemControlError("GoPxL refused the write while running", false);
    };
    QVERIFY(accepted.descriptor);
    auto refused = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(accepted.descriptor->target, false,
            accepted.descriptor->revision, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(refused.error, Error::BackendFailure);
    QCOMPARE(refused.effect, Effect::None);
    QVERIFY(QString::fromStdString(refused.message).contains(
        QStringLiteral("GoPxL refused the write while running")));
    QCOMPARE(writes, 2);

    // An uncertain SDK completion keeps the reason and reports Unknown.
    controller._writeQuickEdit = [&](bool, auto) {
        ++writes;
        throw Gocator::SystemControlError("GoPxL write reply lost", true);
    };
    auto unknown = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(accepted.descriptor->target, false,
            accepted.descriptor->revision, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(unknown.error, Error::BackendFailure);
    QCOMPARE(unknown.effect, Effect::Unknown);
    QVERIFY(QString::fromStdString(unknown.message).contains(QStringLiteral("reply lost")));
    QCOMPARE(writes, 3);
}

void GocatorParameterControlTests::busyAdmissionAndTeardownDrain()
{
    std::atomic<int> completions{0};
    auto gate = std::make_shared<std::promise<void>>();
    auto released = gate->get_future().share();
    {
        GocatorSourceController controller(nullptr);
        controller._systemConnected = [] { return true; };
        controller._readSystem = [released] { released.wait(); return Gocator::SystemState{}; };
        QCOMPARE(controller.requestParameters([&](auto) { ++completions; }).error, DeviceParameterError::None);
        QCOMPARE(controller.requestParameters([&](auto) { ++completions; }).error, DeviceParameterError::Busy);
        gate->set_value();
        // Destruction must finish the accepted callback before returning.
    }
    QCOMPARE(completions.load(), 1);
}

void GocatorParameterControlTests::subscriptionSnapshotAndDelta()
{
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto connection = inventory.parameters.front().target.connectionId;

    std::mutex mutex;
    std::vector<DeviceParameterChange> changes;
    const auto delivery = [&](DeviceParameterChange change) {
        std::lock_guard<std::mutex> lock(mutex);
        changes.push_back(std::move(change));
    };
    QCOMPARE(controller.requestParameterChanges(connection, "watch", delivery).error,
        DeviceParameterError::None);
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !changes.empty();
    }, 3000));
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(changes.front().kind, DeviceParameterChangeKind::Snapshot);
        QCOMPARE(changes.front().sequence, std::uint64_t{1});
        QCOMPARE(changes.front().descriptors.size(), std::size_t{9});
        changes.clear();
    }

    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        auto parameters = fake.scannerData["parameters"].toObject();
        auto settings = parameters["scanModeSettings"].toObject();
        settings["scanMode"] = 3;
        parameters["scanModeSettings"] = settings;
        fake.scannerData["parameters"] = parameters;
    }
    controller.wakeObservationThread();
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !changes.empty();
    }, 3000));
    {
        std::lock_guard<std::mutex> lock(mutex);
        QCOMPARE(changes.front().kind, DeviceParameterChangeKind::Delta);
        QCOMPARE(changes.front().sequence, std::uint64_t{2});
        QCOMPARE(changes.front().descriptors.size(), std::size_t{1});
        QCOMPARE(changes.front().descriptors.front().target.name,
            std::string("/parameters/scanModeSettings/scanMode"));
        QCOMPARE(std::get<std::string>(*changes.front().descriptors.front().value), std::string("Surface"));
        changes.clear();
    }

    bool released = false;
    QCOMPARE(controller.releaseParameterChanges(connection, "watch", [&](auto) { released = true; }).error,
        DeviceParameterError::None);
    QVERIFY(released);
}

void GocatorParameterControlTests::otherObservationsPublishExternalChanges()
{
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto connection = inventory.parameters.front().target.connectionId;

    std::mutex mutex;
    std::vector<DeviceParameterChange> changes;
    QCOMPARE(controller.requestParameterChanges(connection, "watch", [&](DeviceParameterChange change) {
        std::lock_guard<std::mutex> lock(mutex);
        changes.push_back(std::move(change));
    }).error, DeviceParameterError::None);
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !changes.empty();
    }, 3000));
    {
        std::lock_guard<std::mutex> lock(mutex);
        changes.clear();
    }

    // An external GoPxL change is read by an inventory observation that does not itself deliver.
    // The changed leaf must still reach the subscription, not be consumed by the cache update.
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        auto parameters = fake.scannerData["parameters"].toObject();
        auto settings = parameters["scanModeSettings"].toObject();
        settings["scanMode"] = 3;
        parameters["scanModeSettings"] = settings;
        fake.scannerData["parameters"] = parameters;
    }
    auto after = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(after.result.error, DeviceParameterError::None);

    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& change : changes)
            for (const auto& descriptor : change.descriptors)
                if (descriptor.target.name == "/parameters/scanModeSettings/scanMode"
                    && descriptor.value && std::get<std::string>(*descriptor.value) == "Surface")
                    return true;
        return false;
    }, 3000));
    controller.releaseParameterChanges(connection, "watch", [](auto) {});
}

void GocatorParameterControlTests::subscriptionReobservesWritability()
{
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto connection = inventory.parameters.front().target.connectionId;
    const auto revision = find(inventory.parameters, "Scanner", "/parameters/name")->revision;
    QVERIFY(!find(inventory.parameters, "Scanner", "/parameters/name")->writable);

    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        auto properties = fake.scannerSchema["properties"].toObject();
        auto parameters = properties["parameters"].toObject();
        auto fields = parameters["properties"].toObject();
        fields.insert("name", QJsonObject{{"type", "string"}, {"title", "Name"}});
        parameters["properties"] = fields;
        properties["parameters"] = parameters;
        fake.scannerSchema["properties"] = properties;
    }

    std::mutex mutex;
    std::vector<DeviceParameterChange> changes;
    QCOMPARE(controller.requestParameterChanges(connection, "watch", [&](DeviceParameterChange change) {
        std::lock_guard<std::mutex> lock(mutex);
        changes.push_back(std::move(change));
    }).error, DeviceParameterError::None);
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& change : changes)
            for (const auto& descriptor : change.descriptors)
                if (descriptor.target.name == "/parameters/name"
                    && descriptor.writable && descriptor.revision > revision)
                    return true;
        return false;
    }, 3000));
    controller.releaseParameterChanges(connection, "watch", [](auto) {});
}

void GocatorParameterControlTests::resourceReadFailureIsReported()
{
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        fake.failReads = true;
    }
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(inventory.result.error, DeviceParameterError::BackendFailure);
    QVERIFY(QString::fromStdString(inventory.result.message).contains(
        QStringLiteral("fake resource read failure")));
}

void GocatorParameterControlTests::removedLeafRevisionStaysMonotonic()
{
    ResourceFake fake;
    // Same path, distinct scope: removing Scanner/name must not invalidate Sensor/name.
    fake.sensorSchema = fake.scannerSchema;
    auto sensor = fake.scannerData["parameters"].toObject();
    sensor["name"] = "sensor-0";
    fake.sensorData = QJsonObject{{"parameters", sensor}};
    const auto fullSchema = fake.scannerSchema;
    std::mutex mutex;
    std::vector<DeviceParameterChange> changes;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto inventory = [&] {
        auto result = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
            return controller.requestParameters(done);
        });
        controller._parameterWork.waitForFinished();
        return result;
    };
    const auto before = inventory();
    QCOMPARE(before.result.error, DeviceParameterError::None);
    const auto* original = find(before.parameters, "Scanner", "/parameters/name");
    const auto* other = find(before.parameters, "Sensor", "/parameters/name");
    QVERIFY(original && other && original->value && other->value);
    QCOMPARE(std::get<std::string>(*original->value), std::string("scanner-0"));
    QCOMPARE(std::get<std::string>(*other->value), std::string("sensor-0"));
    const auto connection = original->target.connectionId;
    QCOMPARE(controller.requestParameterChanges(connection, "watch", [&](DeviceParameterChange change) {
        std::lock_guard<std::mutex> lock(mutex);
        changes.push_back(std::move(change));
    }).error, DeviceParameterError::None);
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !changes.empty();
    }, 3000));

    const auto unchanged = inventory();
    QCOMPARE(unchanged.result.error, DeviceParameterError::None);
    QCOMPARE(unchanged.parameters.size(), before.parameters.size());
    for (std::size_t i = 0; i < before.parameters.size(); ++i) {
        QCOMPARE(unchanged.parameters[i].target.scope, before.parameters[i].target.scope);
        QCOMPARE(unchanged.parameters[i].target.name, before.parameters[i].target.name);
        QCOMPARE(unchanged.parameters[i].revision, before.parameters[i].revision);
    }
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        auto properties = fake.scannerSchema["properties"].toObject();
        auto parameters = properties["parameters"].toObject();
        auto fields = parameters["properties"].toObject();
        fields.remove("name");
        parameters["properties"] = fields;
        properties["parameters"] = parameters;
        fake.scannerSchema["properties"] = properties;
    }
    const auto removed = inventory();
    QCOMPARE(removed.result.error, DeviceParameterError::None);
    QVERIFY(!find(removed.parameters, "Scanner", "/parameters/name"));
    const auto* retained = find(removed.parameters, "Sensor", "/parameters/name");
    QVERIFY(retained);
    QCOMPARE(retained->revision, other->revision);
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        fake.scannerSchema = fullSchema;
    }
    const auto restored = inventory();
    QCOMPARE(restored.result.error, DeviceParameterError::None);
    const auto* again = find(restored.parameters, "Scanner", "/parameters/name");
    QVERIFY(again);
    QVERIFY(again->revision > original->revision);
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return changes.size() >= 3;
    }, 3000));
    QCOMPARE(controller.releaseParameterChanges(connection, "watch", [](auto) {}).error,
        DeviceParameterError::None);

    std::lock_guard<std::mutex> lock(mutex);
    QCOMPARE(changes.size(), std::size_t{3});
    QCOMPARE(changes[0].kind, DeviceParameterChangeKind::Snapshot);
    QCOMPARE(changes[1].kind, DeviceParameterChangeKind::Delta);
    QVERIFY(changes[1].descriptors.empty());
    QCOMPARE(changes[1].invalidated.size(), std::size_t{1});
    QCOMPARE(changes[1].invalidated.front().scope, original->target.scope);
    QCOMPARE(changes[1].invalidated.front().name, original->target.name);
    QCOMPARE(changes[2].kind, DeviceParameterChangeKind::Delta);
    QVERIFY(changes[2].invalidated.empty());
    QCOMPARE(changes[2].descriptors.size(), std::size_t{1});
    const auto& published = changes[2].descriptors.front();
    QCOMPARE(published.target.scope, original->target.scope);
    QCOMPARE(published.target.name, original->target.name);
    QCOMPARE(published.revision, again->revision);
}

void GocatorParameterControlTests::changeQueueOverflowBecomesResyncSnapshot()
{
    DeviceParameterDescriptor descriptor;
    descriptor.target = {"connection", "Scanner", "/parameters/value", {}};
    descriptor.revision = 1;
    gocator::ParameterNotificationHub hub([&](const std::string& connection,
        const std::string& subscription) {
        DeviceParameterChange snapshot;
        snapshot.connectionId = connection;
        snapshot.subscriptionId = subscription;
        snapshot.descriptors = {descriptor};
        snapshot.revision = descriptor.revision;
        return snapshot;
    });
    std::mutex mutex;
    std::vector<DeviceParameterChange> changes;
    QCOMPARE(hub.add("connection", "watch", [&](DeviceParameterChange change) {
        std::lock_guard<std::mutex> lock(mutex);
        changes.push_back(std::move(change));
    }).error, DeviceParameterError::None);
    hub.publishSnapshot("connection");
    hub.drain();
    QCOMPARE(changes.size(), std::size_t{1});
    QCOMPARE(changes.front().sequence, std::uint64_t{1});

    for (int index = 0; index < 20; ++index) {
        descriptor.revision = 2 + index;
        hub.publishDelta("connection", {descriptor}, {});
    }
    hub.drain();
    bool resync = false;
    std::uint64_t previous = changes.front().sequence;
    for (std::size_t index = 1; index < changes.size(); ++index) {
        const auto& change = changes[index];
        QVERIFY(change.sequence > previous);
        previous = change.sequence;
        if (change.resync) {
            resync = true;
            QCOMPARE(change.kind, DeviceParameterChangeKind::Snapshot);
            QVERIFY(!change.overflowReason.empty());
        }
    }
    QVERIFY(resync);
    QVERIFY(hub.pending("watch") == 0);
}

void GocatorParameterControlTests::deliveryKeepsSequenceOrderAcrossThreads()
{
    DeviceParameterDescriptor descriptor;
    descriptor.target = {"connection", "Scanner", "/parameters/value", {}};
    descriptor.revision = 1;
    gocator::ParameterNotificationHub hub([&](const std::string& connection,
        const std::string& subscription) {
        DeviceParameterChange snapshot;
        snapshot.connectionId = connection;
        snapshot.subscriptionId = subscription;
        snapshot.descriptors = {descriptor};
        snapshot.revision = descriptor.revision;
        return snapshot;
    });
    std::mutex mutex;
    std::vector<std::uint64_t> delivered;
    auto entered = std::make_shared<std::promise<void>>();
    auto enteredFuture = entered->get_future();
    auto secondPopped = std::make_shared<std::promise<void>>();
    auto secondPoppedFuture = secondPopped->get_future();
    auto release = std::make_shared<std::promise<void>>();
    auto released = release->get_future().share();
    std::atomic<int> pops{0};
    QCOMPARE(hub.add("connection", "watch", [&](DeviceParameterChange change) {
        std::lock_guard<std::mutex> lock(mutex);
        delivered.push_back(change.sequence);
    }).error, DeviceParameterError::None);
    hub.publishSnapshot("connection");
    hub.drain();
    // Pause the first drain after its pop and before its delivery. While it is paused, a second
    // drain must not pop the next sequence: the old implementation released the hub lock before
    // this point and got it wrong.
    hub.setAfterPopHookForTest([&] {
        if (pops.fetch_add(1) == 0) {
            entered->set_value();
            released.wait();
        } else {
            secondPopped->set_value();
        }
    });
    descriptor.revision = 2;
    hub.publishDelta("connection", {descriptor}, {});
    descriptor.revision = 3;
    hub.publishDelta("connection", {descriptor}, {});

    auto first = std::async(std::launch::async, [&] { hub.drain(); });
    QCOMPARE(enteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    auto second = std::async(std::launch::async, [&] { hub.drain(); });
    // The second drain must stay blocked before its pop while the first owns the watch lock.
    QCOMPARE(secondPoppedFuture.wait_for(std::chrono::milliseconds(400)), std::future_status::timeout);
    release->set_value();
    first.wait();
    second.wait();
    std::lock_guard<std::mutex> lock(mutex);
    QCOMPARE(delivered, (std::vector<std::uint64_t>{1, 2, 3}));
}

void GocatorParameterControlTests::releaseStopsDelivery()
{
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    const auto connection = inventory.parameters.front().target.connectionId;
    std::atomic<int> deliveries{0};
    QCOMPARE(controller.requestParameterChanges(connection, "watch", [&](DeviceParameterChange) {
        deliveries.fetch_add(1);
    }).error, DeviceParameterError::None);
    QVERIFY(QTest::qWaitFor([&] { return deliveries.load() > 0; }, 3000));
    bool released = false;
    QCOMPARE(controller.releaseParameterChanges(connection, "watch", [&](auto) { released = true; }).error,
        DeviceParameterError::None);
    QVERIFY(released);
    const int afterRelease = deliveries.load();
    controller.wakeObservationThread();
    QVERIFY(QTest::qWaitFor([&] {
        std::lock_guard<std::mutex> lock(controller._observationThreadMutex);
        return !controller._observationRunning;
    }, 3000));
    QCOMPARE(deliveries.load(), afterRelease);
    QCOMPARE(controller.releaseParameterChanges(connection, "watch", [](auto) {}).error,
        DeviceParameterError::NotFound);

    // The observation loop may have returned while its thread object is still joinable. A second
    // subscribe must join that finished thread instead of move-assigning onto it.
    QCOMPARE(controller.requestParameterChanges(connection, "watch-2", [&](DeviceParameterChange) {
        deliveries.fetch_add(1);
    }).error, DeviceParameterError::None);
    QVERIFY(QTest::qWaitFor([&] { return deliveries.load() > afterRelease; }, 3000));
    QCOMPARE(controller.releaseParameterChanges(connection, "watch-2", [](auto) {}).error,
        DeviceParameterError::None);
}

void GocatorParameterControlTests::mapsAndSamplesRangeRejections()
{
    using Access = GocatorParameterTestAccess;
    using Reason = GocatorRangeRejection::Reason;
    static std::vector<DeviceRangeRejectionObservation> observations;
    observations.clear();
    GocatorSourceController controller(nullptr, nullptr,
        +[](const DeviceRangeRejectionObservation& observation) noexcept {
            try { observations.push_back(observation); } catch (...) {}
        });
    QVERIFY(Access::beginRangeRun(controller, false));
    GocatorRangeRejection evidence;
    evidence.reason = Reason::StorageRefused;
    evidence.requestedStorageBytes = 127U;
    for (std::size_t i = 1; i <= 101; ++i) Access::rejectRange(controller, evidence, i);
    QCOMPARE(observations.size(), std::size_t{2});
    QCOMPARE(observations[0].frameSequence, std::uint64_t{1});
    QCOMPARE(observations[1].frameSequence, std::uint64_t{100});
    QCOMPARE(observations.front().requestedStorageBytes, std::uint64_t{127});

    QVERIFY(Access::beginRangeRun(controller, false));
    Access::rejectRange(controller, evidence, 102U);
    QCOMPARE(observations.size(), std::size_t{3});
    QVERIFY(Access::beginRangeRun(controller, true));
    Access::rejectRange(controller, evidence, 103U);
    Access::rejectRange(controller, evidence, 104U);
    QCOMPARE(observations.size(), std::size_t{5});

    const std::pair<Reason, DeviceRangeRejection> mappings[] = {
        {Reason::MissingRange, DeviceRangeRejection::MissingRange},
        {Reason::MissingData, DeviceRangeRejection::MissingData},
        {Reason::InvalidDimensions, DeviceRangeRejection::InvalidDimensions},
        {Reason::UnsupportedFormat, DeviceRangeRejection::UnsupportedFormat},
        {Reason::TruncatedData, DeviceRangeRejection::TruncatedData},
        {Reason::InvalidLayout, DeviceRangeRejection::InvalidLayout},
        {Reason::SizeLimitExceeded, DeviceRangeRejection::SizeLimitExceeded},
        {Reason::StorageRefused, DeviceRangeRejection::StorageRefused},
    };
    for (const auto& [input, expected] : mappings) {
        evidence.reason = input;
        const auto before = observations.size();
        Access::rejectRange(controller, evidence, 105U);
        QCOMPARE(observations.size(), before + 1U);
        QCOMPARE(observations.back().reason, expected);
    }
}


void GocatorParameterControlTests::parameterQueryCapabilityAndAdmission()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    GocatorSourceController controller(nullptr);
    auto* query = qobject_cast<IDeviceParameterQuery*>(&controller);
    QVERIFY(query != nullptr);
    QVERIFY(qobject_cast<IDeviceParameterControl*>(&controller) != nullptr);
    QVERIFY(qobject_cast<IDeviceParameterBatch*>(&controller) == nullptr);
    QVERIFY(qobject_cast<IDeviceEventSource*>(&controller) == nullptr);
    QVERIFY(qobject_cast<IDeviceStructuredValue*>(&controller) == nullptr);

    DeviceCapabilityCatalog catalog;
    DeviceCapabilityCatalogError error;
    QVERIFY(discoverDeviceCapabilities(nullptr, &controller, "connection", 1, {}, &catalog, &error));
    const auto* descriptor = catalog.find(DeviceCapabilityKeys::ParameterQuery);
    QVERIFY(descriptor != nullptr);
    QVERIFY(descriptor->available);
    QCOMPARE(descriptor->major, std::uint16_t{1});
    QCOMPARE(descriptor->minor, std::uint16_t{0});
    QCOMPARE(descriptor->dependencies.size(), std::size_t{1});
    QCOMPARE(descriptor->dependencies.front().key,
        std::string(DeviceCapabilityKeys::Parameters));
    QCOMPARE(descriptor->dependencies.front().major, std::uint16_t{1});
    QVERIFY(catalog.check(DeviceCapabilityKeys::ParameterQuery, 1).available());
    QCOMPARE(catalog.check(DeviceCapabilityKeys::ParameterBatch, 1).status,
        DeviceCapabilityStatus::Absent);
    QCOMPARE(catalog.check(DeviceCapabilityKeys::Events, 1).status,
        DeviceCapabilityStatus::Absent);
    QCOMPARE(catalog.check(DeviceCapabilityKeys::StructuredValues, 1).status,
        DeviceCapabilityStatus::Absent);

    int completions = 0;
    auto done = [&](DeviceParameterQueryPage) { ++completions; };
    const auto noCompletion = controller.requestParameterPage(
        {"id", "Scanner", ""}, std::nullopt, {});
    QCOMPARE(noCompletion.error, Error::InvalidArgument);
    QCOMPARE(noCompletion.effect, Effect::None);
    QVERIFY(!noCompletion.descriptor);
    QCOMPARE(controller.requestParameterPage({"", "Scanner", ""}, std::nullopt, done).error,
        Error::InvalidArgument);
    QCOMPARE(controller.requestParameterPage({"id", "", "name"}, std::nullopt, done).error,
        Error::InvalidArgument);
    QCOMPARE(controller.requestParameterPage(
        {"id", "Scanner", std::string(deviceParameterQueryNameLimit + 1, 'a')},
        std::nullopt, done).error, Error::InvalidArgument);
    QCOMPARE(controller.requestParameterPage(
        {"id", std::string(deviceParameterQueryScopeLimit + 1, 'a'), ""},
        std::nullopt, done).error, Error::InvalidArgument);
    QCOMPARE(controller.requestParameterPage({std::string("id\0x", 4), "Scanner", ""},
        std::nullopt, done).error, Error::InvalidArgument);
    DeviceParameterQueryContinuation continuation;
    continuation.filter = {"id", "Scanner", ""};
    continuation.revision = 1;
    continuation.nextOffset = 1;
    const auto mismatched = controller.requestParameterPage(
        {"id", "Sensor", ""}, continuation, done);
    QCOMPARE(mismatched.error, Error::InvalidArgument);
    QCOMPARE(mismatched.effect, Effect::None);
    QVERIFY(!mismatched.descriptor);
    const auto disconnected = controller.requestParameterPage(
        {"id", "Scanner", ""}, std::nullopt, done);
    QCOMPARE(disconnected.error, Error::Disconnected);
    QCOMPARE(disconnected.effect, Effect::None);
    QVERIFY(!disconnected.descriptor);
    QCOMPARE(completions, 0);
}

void GocatorParameterControlTests::parameterQueryScopedFiltersAvoidUnrelatedScans()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(inventory.result.error, Error::None);
    const auto connection = inventory.parameters.front().target.connectionId;

    Gocator::SystemState state{3, Gocator::SystemState::Running::Ready, false};
    int systemReads = 0;
    controller._readSystem = [&] { ++systemReads; return state; };
    int mutations = 0;
    controller._lifecycle.grab = [&](std::size_t) { ++mutations; return false; };
    controller._lifecycle.stop = [&] { ++mutations; };
    controller._lifecycle.open = [&](const std::string&, std::string*) {
        ++mutations;
        return false;
    };
    controller._lifecycle.close = [&] { ++mutations; };
    fake.scannerReads = 0;
    fake.sensorReads = 0;

    // A scoped query reads only its own scope, never the unrelated resource or System state.
    auto scannerPage = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(scannerPage.result.error, Error::None);
    QCOMPARE(scannerPage.result.effect, Effect::None);
    QVERIFY(!scannerPage.result.descriptor);
    QCOMPARE(scannerPage.connectionId, connection);
    QVERIFY(scannerPage.revision > 0);
    QCOMPARE(scannerPage.offset, std::uint64_t{0});
    QCOMPARE(scannerPage.parameters.size(), std::size_t{5});
    QVERIFY(!scannerPage.continuation);
    QCOMPARE(fake.scannerReads, 1);
    QCOMPARE(fake.sensorReads, 0);
    QCOMPARE(systemReads, 0);
    for (const auto& descriptor : scannerPage.parameters) {
        QCOMPARE(descriptor.target.connectionId, connection);
        QCOMPARE(descriptor.target.scope, std::string("Scanner"));
        QVERIFY(descriptor.target.selectors.empty());
    }

    fake.scannerReads = 0;
    fake.sensorReads = 0;
    systemReads = 0;
    auto sensorPage = awaitPage(controller, {connection, "Sensor", ""});
    QCOMPARE(sensorPage.result.error, Error::None);
    QCOMPARE(sensorPage.parameters.size(), std::size_t{2});
    QCOMPARE(fake.scannerReads, 0);
    QCOMPARE(fake.sensorReads, 1);
    QCOMPARE(systemReads, 0);

    fake.scannerReads = 0;
    fake.sensorReads = 0;
    systemReads = 0;
    auto systemPage = awaitPage(controller, {connection, "System", ""});
    QCOMPARE(systemPage.result.error, Error::None);
    QCOMPARE(systemPage.parameters.size(), std::size_t{2});
    QCOMPARE(fake.scannerReads, 0);
    QCOMPARE(fake.sensorReads, 0);
    QCOMPARE(systemReads, 1);
    const auto systemRevision = systemPage.revision;

    // Exact scope/name preserves access, units, bounds, representation and revision.
    auto namedPage = awaitPage(controller,
        {connection, "Scanner", "/parameters/scanModeSettings/scanLengthMm"});
    const auto* expectedLength = find(inventory.parameters, "Scanner",
        "/parameters/scanModeSettings/scanLengthMm");
    QVERIFY(expectedLength);
    QCOMPARE(namedPage.result.error, Error::None);
    QCOMPARE(namedPage.parameters.size(), std::size_t{1});
    const auto& named = namedPage.parameters.front();
    QVERIFY(named.target.selectors.empty());
    QCOMPARE(named.target.connectionId, expectedLength->target.connectionId);
    QCOMPARE(named.target.scope, expectedLength->target.scope);
    QCOMPARE(named.target.name, expectedLength->target.name);
    QCOMPARE(named.revision, expectedLength->revision);
    QCOMPARE(named.kind, expectedLength->kind);
    QCOMPARE(named.representation, expectedLength->representation);
    QCOMPARE(named.unit, expectedLength->unit);
    QCOMPARE(named.displayName, expectedLength->displayName);
    QCOMPARE(named.writable, expectedLength->writable);
    QVERIFY(named.floatMinimum == expectedLength->floatMinimum);
    QVERIFY(named.floatMaximum == expectedLength->floatMaximum);
    QVERIFY(named.value == expectedLength->value);
    QVERIFY(!namedPage.continuation);

    auto namedSystem = awaitPage(controller, {connection, "System", "quickEditEnabled"});
    const auto* expectedQuick = find(inventory.parameters, "System", "quickEditEnabled");
    QVERIFY(expectedQuick);
    QCOMPARE(namedSystem.result.error, Error::None);
    QCOMPARE(namedSystem.parameters.size(), std::size_t{1});
    QCOMPARE(namedSystem.parameters.front().target.name, expectedQuick->target.name);
    QCOMPARE(namedSystem.parameters.front().writable, expectedQuick->writable);
    QVERIFY(namedSystem.parameters.front().value == expectedQuick->value);

    // Wrong case and wildcard text are exact filter mismatches, not prefix/pattern matching.
    fake.scannerReads = 0;
    fake.sensorReads = 0;
    systemReads = 0;
    const DeviceParameterQueryFilter emptyFilter{connection, "", ""};
    auto allPage = awaitPage(controller, emptyFilter);
    QCOMPARE(allPage.result.error, Error::None);
    QCOMPARE(allPage.parameters.size(), inventory.parameters.size());
    for (std::size_t index = 0; index < inventory.parameters.size(); ++index) {
        QCOMPARE(allPage.parameters[index].target.scope,
            inventory.parameters[index].target.scope);
        QCOMPARE(allPage.parameters[index].target.name,
            inventory.parameters[index].target.name);
        QCOMPARE(allPage.parameters[index].revision,
            inventory.parameters[index].revision);
        QVERIFY(allPage.parameters[index].value == inventory.parameters[index].value);
    }
    QCOMPARE(fake.scannerReads, 1);
    QCOMPARE(fake.sensorReads, 1);
    QCOMPARE(systemReads, 1);

    fake.scannerReads = 0;
    fake.sensorReads = 0;
    systemReads = 0;
    const auto wrongName = awaitPage(controller,
        {connection, "Scanner", "/parameters/scanModeSettings/scanlengthmm"});
    QCOMPARE(wrongName.result.error, Error::None);
    QVERIFY(wrongName.parameters.empty());
    QVERIFY(!wrongName.continuation);
    QVERIFY(wrongName.revision > 0);
    QCOMPARE(fake.scannerReads, 1);
    QCOMPARE(fake.sensorReads, 0);

    const auto wildcardName = awaitPage(controller, {connection, "Scanner", "*"});
    QCOMPARE(wildcardName.result.error, Error::None);
    QVERIFY(wildcardName.parameters.empty());
    QVERIFY(!wildcardName.continuation);

    fake.scannerReads = 0;
    fake.sensorReads = 0;
    systemReads = 0;
    const auto wrongScope = awaitPage(controller, {connection, "scanner", ""});
    QCOMPARE(wrongScope.result.error, Error::None);
    QVERIFY(wrongScope.parameters.empty());
    QVERIFY(!wrongScope.continuation);
    QVERIFY(wrongScope.revision > 0);
    QCOMPARE(fake.scannerReads, 0);
    QCOMPARE(fake.sensorReads, 0);
    QCOMPARE(systemReads, 0);

    const auto wildcardScope = awaitPage(controller, {connection, "Sc*", ""});
    QCOMPARE(wildcardScope.result.error, Error::None);
    QVERIFY(wildcardScope.parameters.empty());
    QVERIFY(!wildcardScope.continuation);

    // A System value change advances only the System leaf revisions: the coherent
    // inventory revision stays.
    state.quickEditEnabled = true;
    auto changedSystem = awaitPage(controller, {connection, "System", ""});
    QCOMPARE(changedSystem.result.error, Error::None);
    QCOMPARE(changedSystem.revision, systemRevision);
    const auto* changedQuick = find(changedSystem.parameters, "System", "quickEditEnabled");
    QVERIFY(changedQuick);
    QVERIFY(changedQuick->revision > expectedQuick->revision);

    QCOMPARE(mutations, 0);
    QVERIFY(fake.writes.empty());
}

void GocatorParameterControlTests::parameterQueryPaginationAndFreshContinuation()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    setLargeScanner(fake, 140);
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    auto inventory = awaitResult<DeviceParameterInventory>(controller, [&](auto done) {
        return controller.requestParameters(done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(inventory.result.error, Error::None);
    const auto connection = inventory.parameters.front().target.connectionId;
    std::vector<DeviceParameterDescriptor> expected;
    for (const auto& descriptor : inventory.parameters)
        if (descriptor.target.scope == "Scanner") expected.push_back(descriptor);
    QCOMPARE(expected.size(), std::size_t{140});
    fake.scannerReads = 0;
    fake.sensorReads = 0;

    const DeviceParameterQueryFilter filter{connection, "Scanner", ""};
    auto first = awaitPage(controller, filter);
    QCOMPARE(first.result.error, Error::None);
    QCOMPARE(first.result.effect, DeviceParameterEffect::None);
    QVERIFY(!first.result.descriptor);
    QCOMPARE(first.connectionId, connection);
    QVERIFY(first.revision > 0);
    QCOMPARE(first.offset, std::uint64_t{0});
    QCOMPARE(first.parameters.size(), deviceParameterQueryPageLimit);
    QVERIFY(first.continuation.has_value());
    QVERIFY(first.continuation->filter == filter);
    QCOMPARE(first.continuation->revision, first.revision);
    QCOMPARE(first.continuation->nextOffset, std::uint64_t{128});
    QCOMPARE(fake.scannerReads, 1);
    QCOMPARE(fake.sensorReads, 0);
    for (std::size_t index = 0; index < first.parameters.size(); ++index) {
        QCOMPARE(first.parameters[index].target.scope, std::string("Scanner"));
        QCOMPARE(first.parameters[index].target.name, expected[index].target.name);
        QCOMPARE(first.parameters[index].revision, expected[index].revision);
        QVERIFY(first.parameters[index].target.selectors.empty());
    }

    const auto continuation = *first.continuation;
    auto second = awaitPage(controller, filter, continuation);
    QCOMPARE(second.result.error, Error::None);
    QCOMPARE(second.connectionId, connection);
    QCOMPARE(second.revision, first.revision);
    QCOMPARE(second.offset, std::uint64_t{128});
    QCOMPARE(second.parameters.size(), std::size_t{12});
    QVERIFY(!second.continuation.has_value());
    QCOMPARE(fake.scannerReads, 2);
    QCOMPARE(fake.sensorReads, 0);
    for (std::size_t index = 0; index < second.parameters.size(); ++index) {
        QCOMPARE(second.parameters[index].target.name, expected[128 + index].target.name);
        QCOMPARE(second.parameters[index].revision, expected[128 + index].revision);
    }

    auto fresh = awaitPage(controller, filter);
    QCOMPARE(fresh.result.error, Error::None);
    QCOMPARE(fresh.revision, first.revision);
    QCOMPARE(fresh.parameters.size(), deviceParameterQueryPageLimit);
    QVERIFY(fresh.continuation.has_value());
    QCOMPARE(fresh.continuation->nextOffset, std::uint64_t{128});
    QCOMPARE(fake.scannerReads, 3);
}

void GocatorParameterControlTests::parameterQueryValueChangeAndRemovedLeaf()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    setLargeScanner(fake, 140);
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto connection = controller.currentConnectionId(3);

    auto initial = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(initial.result.error, Error::None);
    QVERIFY(initial.continuation.has_value());

    // Raise one leaf to revision 5, then change another leaf once so its revision stays below
    // that maximum. That value change advances only the changed leaf's revision.
    for (int index = 0; index < 4; ++index) {
        setLargeScannerValue(fake, QStringLiteral("field000"), 100 + index);
        auto raisedPage = awaitPage(controller, {connection, "Scanner", ""});
        QCOMPARE(raisedPage.result.error, Error::None);
    }
    auto raised = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(raised.result.error, Error::None);
    QVERIFY(raised.continuation.has_value());
    const auto* field000 = find(raised.parameters, "Scanner", "/parameters/field000");
    QVERIFY(field000);
    QCOMPARE(field000->revision, std::uint64_t{5});
    const auto raisedRevision = raised.revision;
    const auto raisedContinuation = *raised.continuation;

    setLargeScannerValue(fake, QStringLiteral("field001"), 999);
    const auto continued = awaitPage(controller, {connection, "Scanner", ""},
        raisedContinuation);
    QCOMPARE(continued.result.error, Error::None);
    QCOMPARE(continued.result.effect, DeviceParameterEffect::None);
    QVERIFY(!continued.result.descriptor);
    QCOMPARE(continued.connectionId, connection);
    QCOMPARE(continued.revision, raisedRevision);
    QCOMPARE(continued.offset, std::uint64_t{128});
    QCOMPARE(continued.parameters.size(), std::size_t{12});
    for (std::size_t index = 0; index < continued.parameters.size(); ++index)
        QCOMPARE(continued.parameters[index].target.name,
            QStringLiteral("/parameters/field%1").arg(128 + index, 3, 10, QLatin1Char('0')).toStdString());

    auto fresh = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(fresh.result.error, Error::None);
    QCOMPARE(fresh.revision, raisedRevision);
    QVERIFY(fresh.continuation.has_value());
    const auto* field001 = find(fresh.parameters, "Scanner", "/parameters/field001");
    QVERIFY(field001);
    QCOMPARE(field001->revision, std::uint64_t{2});
    QVERIFY(field001->revision < field000->revision);
    const auto freshRevision = fresh.revision;
    const auto freshContinuation = *fresh.continuation;

    // Removing a leaf also advances the coherent revision even though no retained maximum moves.
    removeLargeScannerField(fake, QStringLiteral("field139"));
    const auto removedStale = awaitPage(controller, {connection, "Scanner", ""},
        freshContinuation);
    QCOMPARE(removedStale.result.error, Error::Conflict);
    QCOMPARE(removedStale.result.effect, DeviceParameterEffect::None);
    QVERIFY(removedStale.parameters.empty());
    QVERIFY(!removedStale.continuation);

    auto afterRemoval = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(afterRemoval.result.error, Error::None);
    QVERIFY(afterRemoval.revision > freshRevision);
    QCOMPARE(afterRemoval.parameters.size(), deviceParameterQueryPageLimit);
    QVERIFY(afterRemoval.continuation.has_value());
    const auto absent = awaitPage(controller,
        {connection, "Scanner", "/parameters/field139"});
    QCOMPARE(absent.result.error, Error::None);
    QVERIFY(absent.parameters.empty());
    QVERIFY(!absent.continuation);
}

void GocatorParameterControlTests::parameterQueryReconnectAndOffsetRefusal()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    setLargeScanner(fake, 140);
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto oldConnection = controller.currentConnectionId(3);

    auto page = awaitPage(controller, {oldConnection, "Scanner", ""});
    QCOMPARE(page.result.error, Error::None);
    QVERIFY(page.continuation.has_value());
    const auto oldRevision = page.revision;
    const auto oldContinuation = *page.continuation;

    DeviceParameterQueryContinuation outside = oldContinuation;
    outside.nextOffset = 1000;
    const auto outsidePage = awaitPage(controller, {oldConnection, "Scanner", ""}, outside);
    QCOMPARE(outsidePage.result.error, Error::Conflict);
    QCOMPARE(outsidePage.result.effect, DeviceParameterEffect::None);
    QVERIFY(outsidePage.parameters.empty());
    QVERIFY(!outsidePage.continuation);

    Gocator::ConnectionSnapshot snapshot{true, 4, "10.0.0.5", "10.0.0.5"};
    controller._lifecycle.snapshot = [snapshot] { return snapshot; };
    fake.scannerReads = 0;
    fake.sensorReads = 0;
    const auto staleConnection = awaitPage(controller,
        {oldConnection, "Scanner", ""}, oldContinuation);
    QCOMPARE(staleConnection.result.error, Error::Conflict);
    QCOMPARE(staleConnection.result.effect, DeviceParameterEffect::None);
    QCOMPARE(staleConnection.connectionId, oldConnection);
    QVERIFY(staleConnection.parameters.empty());
    QVERIFY(!staleConnection.continuation);
    QCOMPARE(fake.scannerReads, 0);
    QCOMPARE(fake.sensorReads, 0);

    const auto newConnection = controller.currentConnectionId(4);
    auto fresh = awaitPage(controller, {newConnection, "Scanner", ""});
    QCOMPARE(fresh.result.error, Error::None);
    QCOMPARE(fresh.connectionId, newConnection);
    QVERIFY(fresh.revision > 0);
    QVERIFY(fresh.revision != oldRevision);
    QCOMPARE(fresh.parameters.size(), deviceParameterQueryPageLimit);
    QVERIFY(fresh.continuation.has_value());
    QCOMPARE(fake.scannerReads, 1);
    QCOMPARE(fake.sensorReads, 0);
}

void GocatorParameterControlTests::parameterQueryPreservesControlAndCopiesPage()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto connection = controller.currentConnectionId(3);

    auto first = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(first.result.error, Error::None);
    QVERIFY(!first.parameters.empty());
    const auto original = first.parameters.front();
    QVERIFY(original.target.selectors.empty());
    first.parameters.front().target.name = "/mutated";
    first.parameters.front().target.selectors.push_back({"Selector", std::int64_t{7}});
    first.parameters.front().displayName = "mutated";
    first.parameters.front().value = std::string("mutated");

    auto second = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(second.result.error, Error::None);
    const auto& copied = second.parameters.front();
    QCOMPARE(copied.target.scope, original.target.scope);
    QCOMPARE(copied.target.name, original.target.name);
    QVERIFY(copied.target.selectors.empty());
    QCOMPARE(copied.displayName, original.displayName);
    QCOMPARE(copied.revision, original.revision);
    QVERIFY(copied.value == original.value);
    QVERIFY(fake.writes.empty());

    fake.afterWrite = [&fake](const std::string& path, const std::string& value) {
        if (path != "/parameters/scanModeSettings/scanMode") return;
        auto parameters = fake.scannerData["parameters"].toObject();
        auto settings = parameters["scanModeSettings"].toObject();
        settings["scanMode"] = std::stoi(value);
        parameters["scanModeSettings"] = settings;
        fake.scannerData["parameters"] = parameters;
    };
    const auto* scanMode = find(second.parameters, "Scanner",
        "/parameters/scanModeSettings/scanMode");
    QVERIFY(scanMode);
    auto read = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestReadParameter(scanMode->target, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(read.error, Error::None);
    QVERIFY(read.descriptor);
    QCOMPARE(read.descriptor->revision, scanMode->revision);
    // Baseline after the read's full observation, so the comparison below isolates
    // the write itself.
    auto beforeWrite = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(beforeWrite.result.error, Error::None);
    auto write = awaitResult<DeviceParameterResult>(controller, [&](auto done) {
        return controller.requestWriteParameter(scanMode->target, std::string("Surface"),
            scanMode->revision, done);
    });
    controller._parameterWork.waitForFinished();
    QCOMPARE(write.error, Error::None);
    QCOMPARE(write.effect, Effect::Applied);
    QCOMPARE(fake.writes.size(), std::size_t{1});

    auto afterWrite = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(afterWrite.result.error, Error::None);
    // The write changed only the scanMode leaf: its descriptor revision advances
    // (asserted below) while the coherent inventory revision stays.
    QCOMPARE(afterWrite.revision, beforeWrite.revision);
    const auto* changed = find(afterWrite.parameters, "Scanner",
        "/parameters/scanModeSettings/scanMode");
    QVERIFY(changed);
    QVERIFY(changed->value && std::get<std::string>(*changed->value) == "Surface");
    QVERIFY(changed->revision > scanMode->revision);
    QCOMPARE(fake.writes.size(), std::size_t{1});
}

void GocatorParameterControlTests::parameterQueryTeardownDrains()
{
    using Error = DeviceParameterError;
    std::atomic<int> completions{0};
    auto gate = std::make_shared<std::promise<void>>();
    auto released = gate->get_future().share();
    ResourceFake fake;
    auto controller = std::make_unique<GocatorSourceController>(nullptr);
    bindResourceFake(*controller, fake);
    controller->_readResource = [&fake, released](Gocator::ParameterTarget target) {
        released.wait();
        return fake.read(target);
    };
    const auto connection = controller->currentConnectionId(3);
    auto done = [&completions](DeviceParameterQueryPage) { completions.fetch_add(1); };
    QCOMPARE(controller->requestParameterPage(
        {connection, "Scanner", ""}, std::nullopt, done).error, Error::None);
    int busyCallbacks = 0;
    QCOMPARE(controller->requestParameterPage({connection, "Scanner", ""}, std::nullopt,
        [&](DeviceParameterQueryPage) { ++busyCallbacks; }).error, Error::Busy);
    std::thread releaseThread([gate] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        gate->set_value();
    });
    controller.reset();
    releaseThread.join();
    QCOMPARE(completions.load(), 1);
    QCOMPARE(busyCallbacks, 0);
}


void GocatorParameterControlTests::parameterQueryContinuationOffsetBoundary()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    setLargeScanner(fake, 140);
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto connection = controller.currentConnectionId(3);
    const DeviceParameterQueryFilter filter{connection, "Scanner", ""};
    auto first = awaitPage(controller, filter);
    QCOMPARE(first.result.error, Error::None);
    QVERIFY(first.continuation.has_value());
    QCOMPARE(first.parameters.size(), deviceParameterQueryPageLimit);
    const auto continuation = *first.continuation;

    // A continuation offset equal to or past the match count is outside the next page range.
    auto atEnd = continuation;
    atEnd.nextOffset = 140;
    const auto atEndPage = awaitPage(controller, filter, atEnd);
    QCOMPARE(atEndPage.result.error, Error::Conflict);
    QCOMPARE(atEndPage.result.effect, DeviceParameterEffect::None);
    QVERIFY(!atEndPage.result.descriptor);
    QCOMPARE(atEndPage.connectionId, connection);
    QVERIFY(atEndPage.parameters.empty());
    QVERIFY(!atEndPage.continuation);

    auto pastEnd = continuation;
    pastEnd.nextOffset = 141;
    const auto pastEndPage = awaitPage(controller, filter, pastEnd);
    QCOMPARE(pastEndPage.result.error, Error::Conflict);
    QCOMPARE(pastEndPage.result.effect, DeviceParameterEffect::None);
    QVERIFY(!pastEndPage.result.descriptor);
    QCOMPARE(pastEndPage.connectionId, connection);
    QVERIFY(pastEndPage.parameters.empty());
    QVERIFY(!pastEndPage.continuation);

    // An initial query with zero matches and no continuation remains a successful empty page.
    const DeviceParameterQueryFilter emptyFilter{connection, "Scanner", "/parameters/missing"};
    const auto empty = awaitPage(controller, emptyFilter);
    QCOMPARE(empty.result.error, Error::None);
    QCOMPARE(empty.result.effect, DeviceParameterEffect::None);
    QVERIFY(!empty.result.descriptor);
    QCOMPARE(empty.connectionId, connection);
    QVERIFY(empty.parameters.empty());
    QVERIFY(!empty.continuation);
    QCOMPARE(empty.offset, std::uint64_t{0});
    QVERIFY(empty.revision > 0);
}

void GocatorParameterControlTests::parameterQueryRevisionExhaustionFailsClosed()
{
    using Error = DeviceParameterError;
    using Effect = DeviceParameterEffect;
    ResourceFake fake;
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto connection = controller.currentConnectionId(3);
    auto initial = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(initial.result.error, Error::None);
    QVERIFY(initial.revision > 0);

    const auto changeScanMode = [&fake](const int value) {
        auto parameters = fake.scannerData["parameters"].toObject();
        auto settings = parameters["scanModeSettings"].toObject();
        settings["scanMode"] = value;
        parameters["scanModeSettings"] = settings;
        fake.scannerData["parameters"] = parameters;
    };
    controller._inventoryRevision = (std::numeric_limits<std::uint64_t>::max)() - 1;
    changeScanMode(3);
    // A value-only change needs no new inventory revision, so it succeeds at the
    // boundary revision with only the leaf revision advancing.
    auto valueOnly = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(valueOnly.result.error, Error::None);
    QCOMPARE(valueOnly.revision, (std::numeric_limits<std::uint64_t>::max)() - 1);
    const auto* scanMode = find(valueOnly.parameters, "Scanner",
        "/parameters/scanModeSettings/scanMode");
    QVERIFY(scanMode);
    QVERIFY(scanMode->value && std::get<std::string>(*scanMode->value) == "Surface");

    // Removing a leaf advances to the maximum revision. The next target change
    // exhausts the coherent revision; it must not wrap to a reused low revision.
    removeLargeScannerField(fake, QStringLiteral("mode"));
    auto atMax = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(atMax.result.error, Error::None);
    QCOMPARE(atMax.revision, (std::numeric_limits<std::uint64_t>::max)());
    removeLargeScannerField(fake, QStringLiteral("name"));
    changeScanMode(2);
    auto exhausted = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(exhausted.result.error, Error::BackendFailure);
    QCOMPARE(exhausted.result.effect, Effect::None);
    QVERIFY(!exhausted.result.descriptor);
    QVERIFY(exhausted.parameters.empty());
    QVERIFY(!exhausted.continuation);

    auto repeated = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(repeated.result.error, Error::BackendFailure);
    QCOMPARE(repeated.result.effect, Effect::None);
    QVERIFY(repeated.parameters.empty());
    QVERIFY(!repeated.continuation);

    DeviceParameterQueryContinuation continuation;
    continuation.filter = {connection, "Scanner", ""};
    continuation.revision = atMax.revision;
    continuation.nextOffset = 1;
    auto continued = awaitPage(controller, {connection, "Scanner", ""}, continuation);
    QCOMPARE(continued.result.error, Error::BackendFailure);
    QCOMPARE(continued.result.effect, Effect::None);
    QVERIFY(continued.parameters.empty());
    QVERIFY(!continued.continuation);

    changeScanMode(3);
    auto afterChange = awaitPage(controller, {connection, "Scanner", ""});
    QCOMPARE(afterChange.result.error, Error::BackendFailure);
    QVERIFY(afterChange.parameters.empty());
    QVERIFY(!afterChange.continuation);

    auto system = awaitPage(controller, {connection, "System", ""});
    QCOMPARE(system.result.error, Error::BackendFailure);
    QVERIFY(system.parameters.empty());
    QVERIFY(!system.continuation);

    Gocator::ConnectionSnapshot snapshot{true, 4, "10.0.0.5", "10.0.0.5"};
    controller._lifecycle.snapshot = [snapshot] { return snapshot; };
    const auto newConnection = controller.currentConnectionId(4);
    auto reconnected = awaitPage(controller, {newConnection, "Scanner", ""});
    QCOMPARE(reconnected.result.error, Error::BackendFailure);
    QVERIFY(reconnected.parameters.empty());
    QVERIFY(!reconnected.continuation);
    auto reconnectedAgain = awaitPage(controller, {newConnection, "Scanner", ""});
    QCOMPARE(reconnectedAgain.result.error, Error::BackendFailure);
    QVERIFY(reconnectedAgain.parameters.empty());
    QVERIFY(!reconnectedAgain.continuation);
}

void GocatorParameterControlTests::parameterQuerySchemaOnlyChangeAdvancesRevisions()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    setLargeScanner(fake, 140);
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto connection = controller.currentConnectionId(3);
    const DeviceParameterQueryFilter filter{connection, "Scanner", ""};

    auto initial = awaitPage(controller, filter);
    QCOMPARE(initial.result.error, Error::None);
    QVERIFY(initial.continuation.has_value());
    const auto* field001Before = find(initial.parameters, "Scanner", "/parameters/field001");
    QVERIFY(field001Before);
    QVERIFY(!field001Before->integerMinimum && !field001Before->integerMaximum);

    // An unchanged re-observation keeps the coherent and leaf revisions.
    auto unchanged = awaitPage(controller, filter);
    QCOMPARE(unchanged.result.error, Error::None);
    QCOMPARE(unchanged.revision, initial.revision);
    const auto* field001Unchanged = find(unchanged.parameters, "Scanner", "/parameters/field001");
    QVERIFY(field001Unchanged);
    QCOMPARE(field001Unchanged->revision, field001Before->revision);

    const auto mutateField = [&fake](const QString& name, const QJsonObject& patch) {
        std::lock_guard<std::mutex> lock(fake.mutex);
        auto properties = fake.scannerSchema["properties"].toObject();
        auto parameters = properties["parameters"].toObject();
        auto fields = parameters["properties"].toObject();
        auto field = fields[name].toObject();
        for (auto it = patch.begin(); it != patch.end(); ++it) field.insert(it.key(), it.value());
        fields[name] = field;
        parameters["properties"] = fields;
        properties["parameters"] = parameters;
        fake.scannerSchema["properties"] = properties;
    };
    // A schema-only change advances only the leaf revision: the coherent
    // inventory revision stays and the earlier continuation remains valid.
    const auto expectContinuationAfterSchemaChange = [&](const DeviceParameterQueryPage& before,
        DeviceParameterQueryContinuation continuation, const QString& name,
        std::uint64_t leafRevisionBefore, DeviceParameterQueryPage* freshOut) {
        auto fresh = awaitPage(controller, filter);
        QCOMPARE(fresh.result.error, Error::None);
        QCOMPARE(fresh.revision, before.revision);
        const auto* leaf = find(fresh.parameters, "Scanner",
            (QStringLiteral("/parameters/") + name).toStdString());
        QVERIFY(leaf);
        QVERIFY(leaf->revision > leafRevisionBefore);
        const auto continued = awaitPage(controller, filter, continuation);
        QCOMPARE(continued.result.error, Error::None);
        QCOMPARE(continued.result.effect, DeviceParameterEffect::None);
        QVERIFY(!continued.result.descriptor);
        QCOMPARE(continued.connectionId, connection);
        QCOMPARE(continued.revision, before.revision);
        QCOMPARE(continued.offset, std::uint64_t{128});
        QCOMPARE(continued.parameters.size(), std::size_t{12});
        QVERIFY(!continued.continuation);
        *freshOut = std::move(fresh);
    };

    // Bounds change with the same value and writability.
    {
        const auto before = unchanged;
        const auto continuation = *before.continuation;
        const auto leafRevision = find(before.parameters, "Scanner", "/parameters/field001")->revision;
        mutateField(QStringLiteral("field001"),
            QJsonObject{{"minimum", 0}, {"maximum", 200}, {"multipleOf", 1}});
        DeviceParameterQueryPage fresh;
        expectContinuationAfterSchemaChange(before, continuation,
            QStringLiteral("field001"), leafRevision, &fresh);
        const auto* leaf = find(fresh.parameters, "Scanner", "/parameters/field001");
        QVERIFY(leaf);
        QVERIFY(leaf->integerMinimum && *leaf->integerMinimum == 0);
        QVERIFY(leaf->integerMaximum && *leaf->integerMaximum == 200);
        QVERIFY(leaf->integerIncrement && *leaf->integerIncrement == 1);
        unchanged = fresh;
    }

    // Descriptor fields change with the same value and writability.
    {
        auto before = awaitPage(controller, filter);
        QCOMPARE(before.revision, unchanged.revision);
        const auto continuation = *before.continuation;
        const auto leafRevision = find(before.parameters, "Scanner", "/parameters/field002")->revision;
        mutateField(QStringLiteral("field002"), QJsonObject{
            {"title", "Renamed field002"}, {"unit", "mm"}, {"description", "Renamed description"}});
        DeviceParameterQueryPage fresh;
        expectContinuationAfterSchemaChange(before, continuation,
            QStringLiteral("field002"), leafRevision, &fresh);
        const auto* leaf = find(fresh.parameters, "Scanner", "/parameters/field002");
        QVERIFY(leaf);
        QCOMPARE(leaf->displayName, std::string("Renamed field002"));
        QCOMPARE(leaf->unit, std::string("mm"));
        QCOMPARE(leaf->description, std::string("Renamed description"));
        unchanged = fresh;
    }

    // Enum entries appear with the same raw value and writability.
    {
        auto before = awaitPage(controller, filter);
        QCOMPARE(before.revision, unchanged.revision);
        const auto continuation = *before.continuation;
        const auto leafRevision = find(before.parameters, "Scanner", "/parameters/field003")->revision;
        mutateField(QStringLiteral("field003"), QJsonObject{
            {"enum", QJsonArray{103, 3}}, {"enumText", QJsonArray{"Other", "Current"}}});
        DeviceParameterQueryPage fresh;
        expectContinuationAfterSchemaChange(before, continuation,
            QStringLiteral("field003"), leafRevision, &fresh);
        const auto* leaf = find(fresh.parameters, "Scanner", "/parameters/field003");
        QVERIFY(leaf);
        QCOMPARE(leaf->kind, DeviceParameterKind::Enumeration);
        QVERIFY(leaf->enumEntries == (std::vector<std::string>{"Other", "Current"}));
        QVERIFY(leaf->value && std::get<std::string>(*leaf->value) == "Current");
        unchanged = fresh;
    }

    // Reordering the same enum entries keeps the decoded value but changes the descriptor.
    {
        auto before = awaitPage(controller, filter);
        QCOMPARE(before.revision, unchanged.revision);
        const auto continuation = *before.continuation;
        const auto leafRevision = find(before.parameters, "Scanner", "/parameters/field003")->revision;
        mutateField(QStringLiteral("field003"), QJsonObject{
            {"enum", QJsonArray{3, 103}}, {"enumText", QJsonArray{"Current", "Other"}}});
        DeviceParameterQueryPage fresh;
        expectContinuationAfterSchemaChange(before, continuation,
            QStringLiteral("field003"), leafRevision, &fresh);
        const auto* leaf = find(fresh.parameters, "Scanner", "/parameters/field003");
        QVERIFY(leaf);
        QVERIFY(leaf->enumEntries == (std::vector<std::string>{"Current", "Other"}));
        QVERIFY(leaf->value && std::get<std::string>(*leaf->value) == "Current");
    }
    QVERIFY(fake.writes.empty());
}

void GocatorParameterControlTests::parameterQuerySensorFailureDiscardsStagedChanges()
{
    using Error = DeviceParameterError;
    ResourceFake fake;
    setLargeScanner(fake, 140);
    GocatorSourceController controller(nullptr);
    bindResourceFake(controller, fake);
    const auto connection = controller.currentConnectionId(3);
    Gocator::SystemState systemState{3, Gocator::SystemState::Running::Ready, false};
    controller._readSystem = [&systemState] { return systemState; };
    const DeviceParameterQueryFilter filter{connection, "", ""};

    auto initial = awaitPage(controller, filter);
    QCOMPARE(initial.result.error, Error::None);
    QVERIFY(initial.continuation.has_value());
    const auto* field000Before = find(initial.parameters, "Scanner", "/parameters/field000");
    QVERIFY(field000Before);
    const auto scannerRevisionBefore = field000Before->revision;
    const auto* quickBefore = find(initial.parameters, "System", "quickEditEnabled");
    QVERIFY(quickBefore);
    const auto systemRevisionBefore = quickBefore->revision;

    // Scanner and System change, then the Sensor read fails. The full observation must not
    // commit the earlier scopes under the previous inventory revision.
    setLargeScannerValue(fake, QStringLiteral("field000"), 999);
    systemState.quickEditEnabled = true;
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        fake.failSensorReads = true;
    }
    fake.scannerReads = 0;
    fake.sensorReads = 0;
    const auto failed = awaitPage(controller, filter);
    QCOMPARE(failed.result.error, Error::BackendFailure);
    QCOMPARE(failed.result.effect, DeviceParameterEffect::None);
    QVERIFY(!failed.result.descriptor);
    QVERIFY(failed.parameters.empty());
    QVERIFY(!failed.continuation);
    QCOMPARE(fake.scannerReads, 1);
    QCOMPARE(fake.sensorReads, 1);
    QVERIFY(fake.writes.empty());

    // Retrying the pre-failure continuation after Sensor recovers stays valid: the
    // discarded Scanner and System changes are value-only, so re-observing them
    // advances only their leaf revisions under the same coherent revision.
    {
        std::lock_guard<std::mutex> lock(fake.mutex);
        fake.failSensorReads = false;
    }
    const auto continued = awaitPage(controller, filter, *initial.continuation);
    QCOMPARE(continued.result.error, Error::None);
    QCOMPARE(continued.result.effect, DeviceParameterEffect::None);
    QVERIFY(!continued.result.descriptor);
    QCOMPARE(continued.connectionId, connection);
    QCOMPARE(continued.revision, initial.revision);
    QCOMPARE(continued.offset, std::uint64_t{128});
    QCOMPARE(continued.parameters.size(), std::size_t{16});
    QVERIFY(!continued.continuation);

    auto fresh = awaitPage(controller, filter);
    QCOMPARE(fresh.result.error, Error::None);
    QCOMPARE(fresh.revision, initial.revision);
    const auto* field000 = find(fresh.parameters, "Scanner", "/parameters/field000");
    QVERIFY(field000);
    QVERIFY(field000->revision > scannerRevisionBefore);
    QVERIFY(field000->value && std::get<std::int64_t>(*field000->value) == 999);
    auto systemPage = awaitPage(controller, {connection, "System", ""});
    QCOMPARE(systemPage.result.error, Error::None);
    const auto* quick = find(systemPage.parameters, "System", "quickEditEnabled");
    QVERIFY(quick);
    QVERIFY(quick->revision > systemRevisionBefore);
    QVERIFY(quick->value && std::get<bool>(*quick->value));
    QVERIFY(fake.writes.empty());
}

QTEST_MAIN(GocatorParameterControlTests)
#include "GocatorParameterControlTests.moc"
