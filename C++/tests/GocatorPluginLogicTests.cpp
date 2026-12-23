#include <QtTest/QtTest>

#include "Gocator.h"
#include "GocatorAnomalyWarnings.h"
#include "GocatorCatalog.h"
#include "GocatorParameterTree.h"

#include <GoPxLSdk/GoJson.h>

#include <chrono>
#include <clocale>
#include <condition_variable>
#include <limits>
#include <mutex>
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
    void anomalyWarningsAllReported();
    void subscriptionRequiresConnection();
    void disconnectCallbackFenced();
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
    // 10.0.0.6 carries the same real serial on the default port and on 3602:
    // one device, on the non-default endpoint.
    QCOMPARE(entries.size(), std::size_t{2});
    QCOMPARE(entries[0].id, std::string("4021-111"));
    const auto addressOf = [](const playground::DeviceInfo& entry) {
        for (const auto& [key, value] : entry.details)
            if (key == "Address") return value;
        return std::string{};
    };
    QCOMPARE(addressOf(entries[0]), std::string("10.0.0.5"));
    QCOMPARE(addressOf(entries[1]), std::string("10.0.0.6:3602"));
    QCOMPARE(entries[1].id, std::string("4021-222"));

    // A real serial on one endpoint only is no identity proof for the other:
    // without a shared serial or appId linkage both entries stay.
    const std::vector<Gocator::DeviceInfo> emulatorPair{
        {"192.168.0.139", "", "0", true, gocator::kDefaultControlPort},
        {"192.168.0.139", "4021", "191720", false, 4400},
    };
    const auto paired = gocator_catalog::catalog(emulatorPair);
    QCOMPARE(paired.size(), std::size_t{2});
    QCOMPARE(addressOf(paired[0]), std::string("192.168.0.139"));
    QCOMPARE(paired[1].id, std::string("4021-191720"));
    QCOMPARE(addressOf(paired[1]), std::string("192.168.0.139:4400"));
    const std::vector<Gocator::DeviceInfo> emulatorPairReversed{
        {"192.168.0.139", "4021", "191720", false, 4400},
        {"192.168.0.139", "", "0", true, gocator::kDefaultControlPort},
    };
    const auto pairedReversed = gocator_catalog::catalog(emulatorPairReversed);
    QCOMPARE(pairedReversed.size(), std::size_t{2});
    QCOMPARE(pairedReversed[0].id, std::string("4021-191720"));
    QCOMPARE(addressOf(pairedReversed[1]), std::string("192.168.0.139"));

    // Different real serials at one address are different sensors (several
    // GoPxL instances can share an address): both entries stay, own ids.
    const std::vector<Gocator::DeviceInfo> differentSerials{
        {"192.168.0.139", "4021", "111", false, gocator::kDefaultControlPort, "svc-app"},
        {"192.168.0.139", "4021", "222", false, 4400, "emu-app"},
    };
    const auto separate = gocator_catalog::catalog(differentSerials);
    QCOMPARE(separate.size(), std::size_t{2});
    QCOMPARE(separate[0].id, std::string("4021-111"));
    QCOMPARE(addressOf(separate[0]), std::string("192.168.0.139"));
    QCOMPARE(separate[1].id, std::string("4021-222"));
    QCOMPARE(addressOf(separate[1]), std::string("192.168.0.139:4400"));

    // Exact raw emulator announcements (public mapping), both orders of the
    // 192.168.0.139 pair: the 4400 instance carries the appId of the remote
    // sensor instance (127.0.0.1, serial 191720), the 3600 instance's appId is
    // carried by no sensor instance, so only the 4400 entry remains there.
    const std::vector<Gocator::DeviceInfo> rawEmulator{
        {"192.168.0.139", "", "0", true, 4400, "emu-f61f493d-305f-461f-8de3-8b3818fe9064"},
        {"192.168.0.139", "", "0", true, 3600, "d2e49557-1f40-4255-b443-ae16d328567e"},
        {"127.0.0.1", "4021", "191720", false, 0, "emu-f61f493d-305f-461f-8de3-8b3818fe9064"},
        {"192.168.0.105", "", "0", true, 3690, "9be1db9b-1fdd-4219-9b64-7a05c45534db"},
        {"192.168.0.105", "", "0", true, 3610, "6bf68add-411c-4441-aec4-205094323753"},
    };
    const auto rawEntries = gocator_catalog::catalog(rawEmulator);
    QCOMPARE(rawEntries.size(), std::size_t{3});
    const auto rawEmulatorAt139 = [&] {
        for (const auto& entry : rawEntries)
            if (addressOf(entry).rfind("192.168.0.139", 0) == 0) return addressOf(entry);
        return std::string{};
    };
    QCOMPARE(rawEmulatorAt139(), std::string("192.168.0.139:4400"));
    const std::vector<Gocator::DeviceInfo> rawEmulatorReversed{
        {"192.168.0.105", "", "0", true, 3610, "6bf68add-411c-4441-aec4-205094323753"},
        {"192.168.0.139", "", "0", true, 3600, "d2e49557-1f40-4255-b443-ae16d328567e"},
        {"127.0.0.1", "4021", "191720", false, 0, "emu-f61f493d-305f-461f-8de3-8b3818fe9064"},
        {"192.168.0.139", "", "0", true, 4400, "emu-f61f493d-305f-461f-8de3-8b3818fe9064"},
        {"192.168.0.105", "", "0", true, 3690, "9be1db9b-1fdd-4219-9b64-7a05c45534db"},
    };
    const auto rawReversedEntries = gocator_catalog::catalog(rawEmulatorReversed);
    QCOMPARE(rawReversedEntries.size(), std::size_t{3});
    bool reversedHas4400 = false;
    for (const auto& entry : rawReversedEntries)
        if (addressOf(entry) == "192.168.0.139:4400") reversedHas4400 = true;
    QVERIFY(reversedHas4400);

    // The same raw pair without the sensor instance proves nothing: both stay.
    const std::vector<Gocator::DeviceInfo> rawPairOnly{
        {"192.168.0.139", "", "0", true, 3600, "d2e49557-1f40-4255-b443-ae16d328567e"},
        {"192.168.0.139", "", "0", true, 4400, "emu-f61f493d-305f-461f-8de3-8b3818fe9064"},
    };
    const auto unproven = gocator_catalog::catalog(rawPairOnly);
    QCOMPARE(unproven.size(), std::size_t{2});
    QCOMPARE(addressOf(unproven[0]), std::string("192.168.0.139"));
    QCOMPARE(addressOf(unproven[1]), std::string("192.168.0.139:4400"));

    // Three endpoints: the same-serial pair merges, the other sensor stays.
    const std::vector<Gocator::DeviceInfo> threeEndpoints{
        {"192.168.0.139", "4021", "111", false, gocator::kDefaultControlPort, "app-a"},
        {"192.168.0.139", "4021", "111", false, 4400, "app-a"},
        {"192.168.0.139", "4021", "222", false, 4500, "app-b"},
    };
    const auto threeEntries = gocator_catalog::catalog(threeEndpoints);
    QCOMPARE(threeEntries.size(), std::size_t{2});
    QCOMPARE(threeEntries[0].id, std::string("4021-111"));
    QCOMPARE(addressOf(threeEntries[0]), std::string("192.168.0.139:4400"));
    QCOMPARE(threeEntries[1].id, std::string("4021-222"));
    QCOMPARE(addressOf(threeEntries[1]), std::string("192.168.0.139:4500"));

    bool addressInDetails = false;
    for (const auto& [key, value] : entries[0].details)
        if (key == "Address" && value == "10.0.0.5") addressInDetails = true;
    QVERIFY(addressInDetails);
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
    QCOMPARE(virtuals[0].id, std::string("10.0.0.8"));
    QCOMPARE(virtuals[1].id, std::string("10.0.0.9"));
    QVERIFY(virtuals[0].id != virtuals[1].id);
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

void GocatorPluginLogicTests::parametersDataReportsClosedError()
{
    // A read on a closed device reports its reason instead of only an empty document.
    Gocator sensor;
    std::string error = "unchanged";
    QCOMPARE(sensor.getParametersData(Gocator::ParameterTarget::Scanner, &error), std::string("{}"));
    QVERIFY(error.find("disconnected") != std::string::npos);
}

QTEST_MAIN(GocatorPluginLogicTests)
#include "GocatorPluginLogicTests.moc"
