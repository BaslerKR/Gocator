#include <QtTest/QtTest>

#include "Gocator.h"
#include "GocatorAnomalyWarnings.h"
#include "GocatorCatalog.h"
#include "GocatorParameterTree.h"
#include "GocatorScopeProblem.h"

#include <GoPxLSdk/GoJson.h>

#include <chrono>
#include <clocale>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace
{

using GoPxLSdk::GoJson;

[[nodiscard]] const gocator::ParameterLeaf* findLeaf(const std::vector<gocator::ParameterLeaf>& leaves,
                                                     const std::string& path)
{
    for (const auto& leaf : leaves)
        if (leaf.path == path) return &leaf;
    return nullptr;
}

const char* const kScannerSchema = R"JSON({
  "type": "object",
  "properties": {"parameters": {"type": "object", "properties": {
    "scanModeSettings": {"type": "object", "title": "Scan mode settings", "properties": {
      "scanMode": {"type": "integer", "title": "Scan mode", "enum": [2, 3], "enumText": ["Profile", "Surface"]},
      "scanLengthMm": {"type": "number", "title": "Scan length", "unit": "mm", "minimum": 1, "maximum": 1000},
      "intensityEnabled": {"type": "boolean", "title": "Intensity"}}},
    "name": {"type": "string", "title": "Name", "readOnly": true},
    "mode": {"type": "integer", "title": "Mode", "readOnly": true}}}}
})JSON";

const char* const kScannerData = R"JSON({
  "parameters": {
    "scanModeSettings": {"scanMode": 2, "scanLengthMm": 20.0, "intensityEnabled": true},
    "name": "scanner-0", "mode": 7}
})JSON";

const char* const kSensorSchema = R"JSON({
  "type": "object",
  "properties": {"parameters": {"type": "object", "properties": {
    "exposureSettings": {"type": "object", "title": "Exposure", "properties": {
      "exposureMode": {"type": "integer", "title": "Exposure mode"},
      "singleExposure": {"type": "integer", "title": "Exposure", "unit": "us", "minimum": 10, "maximum": 100000}}}}}}
})JSON";

const char* const kSensorData = R"JSON({
  "parameters": {"exposureSettings": {"exposureMode": 0, "singleExposure": 1000}}
})JSON";

} // namespace

class GocatorPluginLogicTests : public QObject
{
    Q_OBJECT
private slots:
    void resourceTreeStructure();
    void resourceWriteEncoding();
    void integerDecoding();
    void integerBoundOutOfRangeIsMarked();
    void catalogDeduplicatesEndpoints();
    void catalogStableIdentity();
    void endpointKeepsItsIdInEverySearch();
    void anomalyWarningsAllReported();
    void scopeProblemIsReadAgainUntilItIsGone();
    void subscriptionRequiresConnection();
    void disconnectCallbackFenced();
    void sensorAndServiceAtOneAddressStaySeparate();
    void parametersDataReportsClosedError();
};

void GocatorPluginLogicTests::resourceTreeStructure()
{
    const auto scanner = gocator::flattenResource(GoJson(kScannerSchema), GoJson(kScannerData));
    const auto* scanMode = findLeaf(scanner, "/parameters/scanModeSettings/scanMode");
    const auto* scanLength = findLeaf(scanner, "/parameters/scanModeSettings/scanLengthMm");
    const auto* intensity = findLeaf(scanner, "/parameters/scanModeSettings/intensityEnabled");
    const auto* name = findLeaf(scanner, "/parameters/name");
    const auto* mode = findLeaf(scanner, "/parameters/mode");
    QVERIFY(scanMode && scanLength && intensity && name && mode);

    QCOMPARE(scanMode->type, playground::ParameterType::Choice);
    const std::vector<std::string> expectedChoices{"Profile", "Surface"};
    QCOMPARE(scanMode->choices, expectedChoices);
    const std::vector<std::string> expectedScanGroup{"Scan mode settings"};
    QCOMPARE(scanMode->group, expectedScanGroup);
    QVERIFY(!scanMode->readOnly);
    QVERIFY(gocator::leafValue(*scanMode, GoJson(kScannerData)) == std::make_optional<playground::ParameterValue>(std::string("Profile")));

    QCOMPARE(scanLength->type, playground::ParameterType::Real);
    QCOMPARE(scanLength->unit, std::string("mm"));
    QVERIFY(scanLength->minimum && std::get<double>(*scanLength->minimum) == 1.0);
    QVERIFY(scanLength->maximum && std::get<double>(*scanLength->maximum) == 1000.0);
    QVERIFY(gocator::leafValue(*scanLength, GoJson(kScannerData)) == std::make_optional<playground::ParameterValue>(20.0));

    QCOMPARE(intensity->type, playground::ParameterType::Boolean);
    QVERIFY(gocator::leafValue(*intensity, GoJson(kScannerData)) == std::make_optional<playground::ParameterValue>(true));

    QVERIFY(name->readOnly);
    QVERIFY(gocator::leafValue(*name, GoJson(kScannerData)) == std::make_optional<playground::ParameterValue>(std::string("scanner-0")));
    QVERIFY(mode->readOnly);

    const auto sensor = gocator::flattenResource(GoJson(kSensorSchema), GoJson(kSensorData));
    const auto* exposure = findLeaf(sensor, "/parameters/exposureSettings/singleExposure");
    QVERIFY(exposure);
    const std::vector<std::string> expectedExposureGroup{"Exposure"};
    QCOMPARE(exposure->group, expectedExposureGroup);
    QCOMPARE(exposure->unit, std::string("us"));
    QVERIFY(exposure->minimum && std::get<std::int64_t>(*exposure->minimum) == 10);
    QVERIFY(exposure->maximum && std::get<std::int64_t>(*exposure->maximum) == 100000);
    const auto exposureValue = gocator::leafValue(*exposure, GoJson(kSensorData));
    const std::optional<playground::ParameterValue> expectedExposureValue(std::int64_t(1000));
    QVERIFY(exposureValue == expectedExposureValue);
}

void GocatorPluginLogicTests::resourceWriteEncoding()
{
    const auto scanner = gocator::flattenResource(GoJson(kScannerSchema), GoJson(kScannerData));
    const auto* scanMode = findLeaf(scanner, "/parameters/scanModeSettings/scanMode");
    const auto* scanLength = findLeaf(scanner, "/parameters/scanModeSettings/scanLengthMm");
    const auto* intensity = findLeaf(scanner, "/parameters/scanModeSettings/intensityEnabled");
    QVERIFY(scanMode && scanLength && intensity);

    QCOMPARE(gocator::encodeLeafWrite(*scanMode, std::string("Surface")), std::string("3"));
    QCOMPARE(gocator::encodeLeafWrite(*scanMode, std::string("Bolt")), std::string{});
    QCOMPARE(gocator::encodeLeafWrite(*scanMode, std::int64_t{3}), std::string{});
    QCOMPARE(gocator::encodeLeafWrite(*scanLength, 25.5), std::string("25.5"));
    // JSON has a point in every locale.
    const std::string locale = std::setlocale(LC_NUMERIC, nullptr);
    if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") || std::setlocale(LC_NUMERIC, "German"))
        QCOMPARE(gocator::encodeLeafWrite(*scanLength, 25.5), std::string("25.5"));
    std::setlocale(LC_NUMERIC, locale.c_str());
    QCOMPARE(gocator::encodeLeafWrite(*intensity, true), std::string("true"));
    QCOMPARE(gocator::encodeLeafWrite(*intensity, std::string("yes")), std::string{});

    gocator::ParameterLeaf text;
    text.type = playground::ParameterType::Text;
    const std::string quoted = std::string("\"a\\\"b\\n\"");
    QVERIFY(gocator::encodeLeafWrite(text, std::string("a\"b\n")) == quoted);
}

void GocatorPluginLogicTests::integerDecoding()
{
    const auto leavesFor = [](const char* data) {
        return gocator::flattenResource(
            GoJson(R"({"type":"object","properties":{"position":{"type":"integer"}}})"), GoJson(data));
    };
    const auto valueOf = [&leavesFor](const char* data) {
        const auto leaves = leavesFor(data);
        const auto* leaf = findLeaf(leaves, "/position");
        return leaf ? gocator::leafValue(*leaf, GoJson(data)) : std::nullopt;
    };

    using Expected = std::optional<playground::ParameterValue>;
    QVERIFY(valueOf(R"({"position": 7})") == Expected(std::int64_t{7}));
    QVERIFY(valueOf(R"({"position": 2.9})") == Expected(std::int64_t{2}));
    QVERIFY(valueOf(R"({"position": "42"})") == Expected(std::int64_t{42}));
    QVERIFY(valueOf(R"({"position": "9223372036854775807"})")
            == Expected(std::numeric_limits<std::int64_t>::max()));
    QVERIFY(!valueOf(R"({"position": 9223372036854775808})").has_value());
    QVERIFY(!valueOf(R"({"position": "not-a-number"})").has_value());
    QVERIFY(!valueOf(R"({})").has_value());

    // Fractional bounds truncate toward zero, as the former QJson projection did.
    const auto leaves = gocator::flattenResource(
        GoJson(R"({"type":"object","properties":{"position":{"type":"integer","minimum":-5.75,"maximum":9.75,"multipleOf":2.75}}})"),
        GoJson(R"({"position": 1})"));
    const auto* leaf = findLeaf(leaves, "/position");
    QVERIFY(leaf);
    QVERIFY(leaf->minimum && std::get<std::int64_t>(*leaf->minimum) == -5);
    QVERIFY(leaf->maximum && std::get<std::int64_t>(*leaf->maximum) == 9);
    QVERIFY(leaf->step && std::get<std::int64_t>(*leaf->step) == 2);
}

void GocatorPluginLogicTests::integerBoundOutOfRangeIsMarked()
{
    const auto leaves = gocator::flattenResource(
        GoJson(R"({"type":"object","properties":{"position":{"type":"integer","minimum":-1.8446744073709552e19}}})"),
        GoJson(R"({"position": 1})"));
    const auto* leaf = findLeaf(leaves, "/position");
    QVERIFY(leaf);
    QVERIFY(!leaf->minimum.has_value());
    QVERIFY(!leaf->observationError.empty());
}

void GocatorPluginLogicTests::catalogDeduplicatesEndpoints()
{
    const std::vector<Gocator::DeviceInfo> devices{
        {"10.0.0.5", "4021", "111", false, gocator::kDefaultControlPort},
        {"10.0.0.5", "", "0", true, gocator::kDefaultControlPort},
        {"10.0.0.6", "4021", "222", false, gocator::kDefaultControlPort},
        {"10.0.0.6", "4021", "222", false, 3602},
        {"10.0.0.7", "4021", "333", false, 0},
    };
    const auto entries = gocator_catalog::catalog(devices);
    QCOMPARE(entries.size(), std::size_t{3});
    QCOMPARE(entries[0].id, std::string("4021-111"));
    QCOMPARE(gocator_catalog::connectTarget(entries[0]), std::string("10.0.0.5"));
    QCOMPARE(gocator_catalog::connectTarget(entries[1]), std::string("10.0.0.6"));
    QCOMPARE(gocator_catalog::connectTarget(entries[2]), std::string("10.0.0.6:3602"));

    QCOMPARE(entries[1].id, std::string("4021-222"));
    QCOMPARE(entries[2].id, std::string("4021-222:3602"));
    QVERIFY(entries[0].name.find("4021") != std::string::npos);
}

void GocatorPluginLogicTests::catalogStableIdentity()
{
    // A real sensor keeps its model+serial id when its address changes (DHCP).
    const auto before = gocator_catalog::catalog(
        {Gocator::DeviceInfo{"10.0.0.5", "4021", "424242", false, gocator::kDefaultControlPort}});
    const auto after = gocator_catalog::catalog(
        {Gocator::DeviceInfo{"10.0.0.99", "4021", "424242", false, gocator::kDefaultControlPort}});
    QCOMPARE(before.size(), std::size_t{1});
    QCOMPARE(after.size(), std::size_t{1});
    QCOMPARE(before.front().id, after.front().id);
    QCOMPARE(before.front().id, std::string("4021-424242"));

    // Virtual and serial-less sensors have no stable serial: the address is the identity,
    // and distinct virtual sensors stay distinct.
    const auto virtuals = gocator_catalog::catalog({
        Gocator::DeviceInfo{"10.0.0.8", "", "0", true, gocator::kDefaultControlPort},
        Gocator::DeviceInfo{"10.0.0.9", "", "0", true, gocator::kDefaultControlPort},
    });
    QCOMPARE(virtuals.size(), std::size_t{2});
    QCOMPARE(virtuals[0].id, std::string("10.0.0.8:3600"));
    QCOMPARE(virtuals[1].id, std::string("10.0.0.9:3600"));
    QVERIFY(virtuals[0].id != virtuals[1].id);
}

void GocatorPluginLogicTests::endpointKeepsItsIdInEverySearch()
{
    const std::vector<Gocator::DeviceInfo> devices{
        {"10.0.0.6", "4021", "222", false, gocator::kDefaultControlPort},
        {"10.0.0.6", "4021", "222", false, 3602},
        {"10.0.0.8", "", "0", true, gocator::kDefaultControlPort},
        {"10.0.0.8", "4021", "191720", true, 4400},
    };
    const auto all = gocator_catalog::catalog(devices);
    QCOMPARE(all.size(), devices.size());
    std::set<std::string> ids;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        QVERIFY(ids.insert(all[i].id).second);
        const auto target = gocator_catalog::connectTarget(all[i]);
        QCOMPARE(target, gocator::targetIdForDevice(devices[i]));
        // An address alone is no id: findDevice() has to choose the port.
        QVERIFY(all[i].id != devices[i].address);

        // The other answers of the search are missing.
        const auto alone = gocator_catalog::catalog({devices[i]});
        QCOMPARE(alone.size(), std::size_t{1});
        QCOMPARE(alone.front().id, all[i].id);

        // The user typed the address.
        const auto typed = gocator_catalog::announcedEntry(devices, target);
        QVERIFY(typed.has_value());
        QCOMPARE(typed->id, all[i].id);
        QCOMPARE(gocator_catalog::connectTarget(*typed), target);
    }
    QVERIFY(!gocator_catalog::announcedEntry(devices, "10.0.0.6:4500").has_value());

    // One sensor on two networks is one device.
    const auto twoNetworks = gocator_catalog::catalog({
        Gocator::DeviceInfo{"10.0.0.6", "4021", "222", false, gocator::kDefaultControlPort},
        Gocator::DeviceInfo{"10.1.0.6", "4021", "222", false, gocator::kDefaultControlPort},
    });
    QCOMPARE(twoNetworks.size(), std::size_t{1});
    QCOMPARE(gocator_catalog::connectTarget(twoNetworks.front()), std::string("10.0.0.6"));
}

void GocatorPluginLogicTests::anomalyWarningsAllReported()
{
    const auto oneRangeAnomaly = [] {
        GocatorFrameAnomalies anomalies;
        GocatorRangeRejection evidence;
        evidence.reason = GocatorRangeRejection::Reason::TruncatedData;
        evidence.part = 0;
        evidence.partCount = 1;
        evidence.width = 640;
        evidence.height = 480;
        evidence.frameRetained = true;
        evidence.rangeRetained = true;
        anomalies.add(evidence);
        return anomalies;
    };

    // Device::log() combines repeated messages, so every anomaly is composed every time;
    // there is no Live/Single admission counting in the plugin any more.
    for (int index = 0; index < 3; ++index) {
        const auto texts = gocator_warnings::anomalyWarnings(oneRangeAnomaly());
        QCOMPARE(texts.size(), std::size_t{1});
        QVERIFY(texts.front().find("truncated") != std::string::npos);
        QVERIFY(texts.front().find("640x480") != std::string::npos);
        QVERIFY(texts.front().find("published") != std::string::npos);
    }

    // Overflow occurrences are expanded into one text each.
    auto overflow = oneRangeAnomaly();
    overflow.rangeOverflowByReason[static_cast<std::size_t>(GocatorRangeRejection::Reason::TruncatedData)] = 2;
    QCOMPARE(gocator_warnings::anomalyWarnings(overflow).size(), std::size_t{3});
}

void GocatorPluginLogicTests::subscriptionRequiresConnection()
{
    // Without a sensor there is nothing to subscribe: the call fails cleanly, unsubscribing a
    // closed device is a no-op, and cache invalidation does not crash. On the former code none
    // of these calls existed and no notification could ever arrive.
    Gocator sensor;
    std::string error;
    bool notified = false;
    QVERIFY(!sensor.subscribeToParameterChanges([&](Gocator::ParameterTarget) { notified = true; },
                                                [&] { notified = true; }, &error));
    QVERIFY(!error.empty());
    sensor.unsubscribeFromParameterChanges();
    sensor.unsubscribeFromParameterChanges();
    sensor.invalidateParameterCache(Gocator::ParameterTarget::Scanner);
    sensor.invalidateParameterCache(Gocator::ParameterTarget::Sensor);
    sensor.invalidateParameterCache(Gocator::ParameterTarget::System);
    QVERIFY(!notified);
}


void GocatorPluginLogicTests::disconnectCallbackFenced()
{
    // SetDisconnectHandler(nullptr) does not promise to wait for a running handler, so the
    // core fences it: unsubscribe returns only after the callback ended, and no callback
    // runs after that. The callback below blocks until the test releases it.
    Gocator sensor;
    std::mutex gateMutex;
    std::condition_variable gateCv;
    bool release = false;
    std::atomic<int> entered{0};
    std::atomic<int> finished{0};
    sensor.installSubscriptionCallbacksForTest({}, [&] {
        entered.fetch_add(1);
        {
            std::unique_lock<std::mutex> lock(gateMutex);
            gateCv.wait(lock, [&] { return release; });
        }
        finished.fetch_add(1);
    });

    std::thread notifyThread([&] { sensor.notifyDisconnectedForTest(); });
    while (entered.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));

    std::atomic<bool> unsubscribed{false};
    std::thread unsubscribeThread([&] {
        sensor.unsubscribeFromParameterChanges();
        unsubscribed.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    QVERIFY(!unsubscribed.load());

    {
        std::lock_guard<std::mutex> lock(gateMutex);
        release = true;
    }
    gateCv.notify_all();
    notifyThread.join();
    unsubscribeThread.join();
    QVERIFY(unsubscribed.load());
    QCOMPARE(finished.load(), 1);

    // After unsubscribe returned, no further callback reaches the owner.
    sensor.notifyDisconnectedForTest();
    sensor.notifyResourceChangedForTest(Gocator::ParameterTarget::Scanner);
    QCOMPARE(finished.load(), 1);
}

void GocatorPluginLogicTests::sensorAndServiceAtOneAddressStaySeparate()
{
    // Two GoPxL instances on one computer. Only the names tell a user which one has the sensor.
    const std::vector<Gocator::DeviceInfo> devices{
        {"192.168.0.139", "", "0", true, gocator::kDefaultControlPort},
        {"192.168.0.139", "4021", "191720", true, 4400},
    };
    const auto entries = gocator_catalog::catalog(devices);
    QCOMPARE(entries.size(), std::size_t{2});
    QCOMPARE(entries[0].id, std::string("192.168.0.139:3600"));
    QCOMPARE(entries[0].name, std::string("Unknown (Virtual) - 192.168.0.139"));
    QCOMPARE(entries[1].id, std::string("192.168.0.139:4400"));
    QCOMPARE(entries[1].name, std::string("G4021 (Virtual) - 192.168.0.139:4400"));
}

void GocatorPluginLogicTests::parametersDataReportsClosedError()
{
    // A read on a closed device reports its reason instead of only an empty document.
    Gocator sensor;
    std::string error = "unchanged";
    QCOMPARE(sensor.getParametersData(Gocator::ParameterTarget::Scanner, &error), std::string("{}"));
    QVERIFY(error.find("disconnected") != std::string::npos);
}

void GocatorPluginLogicTests::scopeProblemIsReadAgainUntilItIsGone()
{
    GocatorScopeProblem scope;
    // Declared well at first: nothing to show and nothing to read again.
    QVERIFY(!scope.update(""));
    QVERIFY(!scope.takeRetry());

    // A later read fails. No notification follows, so the plugin itself has to read again.
    QVERIFY(scope.update("could not be read: timeout"));
    QVERIFY(scope.takeRetry());
    // A notification during the wait neither shows the same problem again nor schedules a second read.
    QVERIFY(!scope.update("could not be read: timeout"));
    QVERIFY(!scope.takeRetry());

    // Still failing when the read is due, so another one follows.
    QVERIFY(scope.retryDue());
    QVERIFY(!scope.update("could not be read: timeout"));
    QVERIFY(scope.takeRetry());

    // The next read works: the line goes away and the reads end.
    QVERIFY(scope.retryDue());
    QVERIFY(scope.update(""));
    QVERIFY(scope.text().empty());
    QVERIFY(!scope.takeRetry());

    // A read that a notification caused can solve the problem before the scheduled one is due.
    QVERIFY(scope.update("could not be read: timeout"));
    QVERIFY(scope.takeRetry());
    QVERIFY(scope.update(""));
    QVERIFY(!scope.retryDue());
}

QTEST_MAIN(GocatorPluginLogicTests)
#include "GocatorPluginLogicTests.moc"
