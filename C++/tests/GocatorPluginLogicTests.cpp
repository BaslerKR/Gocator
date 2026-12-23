#include <QtTest/QtTest>

#include "Gocator.h"
#include "GocatorAnomalyWarnings.h"
#include "GocatorCatalog.h"
#include "GocatorParameterTree.h"

#include <GoPxLSdk/GoJson.h>

#include <limits>
#include <string>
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
    void anomalyWarningsRateLimit();
    void subscriptionRequiresConnection();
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

    QCOMPARE(scanMode->type, gocator::ParameterLeafType::Choice);
    const std::vector<std::string> expectedChoices{"Profile", "Surface"};
    QCOMPARE(scanMode->choices, expectedChoices);
    const std::vector<std::string> expectedScanGroup{"Scan mode settings"};
    QCOMPARE(scanMode->group, expectedScanGroup);
    QVERIFY(!scanMode->readOnly);
    QVERIFY(gocator::leafValue(*scanMode, GoJson(kScannerData)) == std::make_optional<gocator::ParameterLeafValue>(std::string("Profile")));

    QCOMPARE(scanLength->type, gocator::ParameterLeafType::Real);
    QCOMPARE(scanLength->unit, std::string("mm"));
    QVERIFY(scanLength->minimum && std::get<double>(*scanLength->minimum) == 1.0);
    QVERIFY(scanLength->maximum && std::get<double>(*scanLength->maximum) == 1000.0);
    QVERIFY(gocator::leafValue(*scanLength, GoJson(kScannerData)) == std::make_optional<gocator::ParameterLeafValue>(20.0));

    QCOMPARE(intensity->type, gocator::ParameterLeafType::Boolean);
    QVERIFY(gocator::leafValue(*intensity, GoJson(kScannerData)) == std::make_optional<gocator::ParameterLeafValue>(true));

    QVERIFY(name->readOnly);
    QVERIFY(gocator::leafValue(*name, GoJson(kScannerData)) == std::make_optional<gocator::ParameterLeafValue>(std::string("scanner-0")));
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
    const std::optional<gocator::ParameterLeafValue> expectedExposureValue(std::int64_t(1000));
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
    QCOMPARE(gocator::encodeLeafWrite(*intensity, true), std::string("true"));
    QCOMPARE(gocator::encodeLeafWrite(*intensity, std::string("yes")), std::string{});

    gocator::ParameterLeaf text;
    text.type = gocator::ParameterLeafType::Text;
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

    using Expected = std::optional<gocator::ParameterLeafValue>;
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
    QCOMPARE(entries[0].targetId, std::string("10.0.0.5"));
    QCOMPARE(entries[0].id, std::string("4021-111"));
    QCOMPARE(entries[1].targetId, std::string("10.0.0.6"));
    QCOMPARE(entries[2].targetId, std::string("10.0.0.6:3602"));
    QCOMPARE(entries[2].id, std::string("4021-222"));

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

void GocatorPluginLogicTests::anomalyWarningsRateLimit()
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

    gocator_warnings::AnomalyWarnings warnings;
    const auto first = warnings.report(oneRangeAnomaly(), false);
    QCOMPARE(first.size(), std::size_t{1});
    QVERIFY(first.front().find("truncated") != std::string::npos);
    QVERIFY(first.front().find("640x480") != std::string::npos);
    QVERIFY(first.front().find("published") != std::string::npos);
    // Live repeats are admitted again only at the hundredth occurrence.
    for (int index = 0; index < 98; ++index)
        QVERIFY(warnings.report(oneRangeAnomaly(), false).empty());
    QCOMPARE(warnings.report(oneRangeAnomaly(), false).size(), std::size_t{1});

    // Single reports every dataset.
    for (int index = 0; index < 3; ++index)
        QCOMPARE(warnings.report(oneRangeAnomaly(), true).size(), std::size_t{1});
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

QTEST_MAIN(GocatorPluginLogicTests)
#include "GocatorPluginLogicTests.moc"
