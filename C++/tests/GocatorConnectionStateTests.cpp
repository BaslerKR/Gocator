#include "Internal/GocatorConnection.h"

#include <GoPxLSdk/Def.h>
#include <GoPxLSdk/GoChannelError.h>

#include "Gocator.h"
#include <GoPxLSdk/GoDataSet.h>
#include <QProcess>
#include <QTcpServer>
#include <QtTest/QtTest>
#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

class FakeSystemControl final : public gocator::GocatorSystemControl
{
public:
    GoPxLSdk::GoSystem::State state = GoPxLSdk::GoSystem::State::Ready;
    int starts = 0;
    int stops = 0;
    bool stateTimeout = false;
    bool startTimeout = false;
    bool stopTimeout = false;
    bool startRefused = false;
    bool stopRefused = false;

    GoPxLSdk::GoSystem::State runningState() override
    {
        if (stateTimeout) throw GoPxLSdk::GoChannelError("state timeout");
        return state;
    }

    void start() override
    {
        ++starts;
        if (startTimeout) throw GoPxLSdk::GoChannelError("start timeout");
        if (startRefused) throw std::runtime_error("start refused");
        state = GoPxLSdk::GoSystem::State::Running;
    }

    void stop() override
    {
        ++stops;
        if (stopTimeout) throw GoPxLSdk::GoChannelError("stop timeout");
        if (stopRefused) throw std::runtime_error("stop refused");
        state = GoPxLSdk::GoSystem::State::Ready;
    }
};

std::unique_ptr<FakeSystemControl> control()
{
    return std::make_unique<FakeSystemControl>();
}

gocator::GocatorConnectionConfig config()
{
    return {"127.0.0.1", gocator::kDefaultControlPort, 1000};
}

}

class GocatorConnectionStateTests final : public QObject
{
    Q_OBJECT
private slots:
    void confirmedStartAndAlreadyRunning();
    void stateQueryTimeoutDoesNotStart();
    void conflictDoesNotStart();
    void startTimeoutDoesNotClaimOwnership();
    void stopTimeoutRetainsOwnershipAndBlocksAttach();
    void uncertainStopClearsOnlyAfterObservedStop();
    void attachNeverStarts();
    void attachedReplayIsNeverStopped();
    void receiveCallbackControlReturns_data();
    void receiveCallbackControlReturns();
    void silentControlPortFailsWithinLimit();
    void refusedLocalPortFailsFast();
    void listeningLocalPortPasses();
    void invalidAddressFailsImmediately();
    void connectToSilentAddressDoesNotHang();
    void onlyUnreturnedFailuresReachTheLog();
};

void GocatorConnectionStateTests::confirmedStartAndAlreadyRunning()
{
    auto fake = control();
    auto* pointer = fake.get();
    gocator::GocatorConnection connection(config(), std::move(fake));
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::Started);
    QCOMPARE(pointer->starts, 1);
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::AlreadyRunning);
    QCOMPARE(pointer->starts, 1);
    QCOMPARE(connection.tryStop(), gocator::GocatorStopResult::Stopped);
    QCOMPARE(pointer->stops, 1);
}

void GocatorConnectionStateTests::stateQueryTimeoutDoesNotStart()
{
    auto fake = control();
    auto* pointer = fake.get();
    pointer->stateTimeout = true;
    gocator::GocatorConnection connection(config(), std::move(fake));
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::StateUnknown);
    QCOMPARE(pointer->starts, 0);
}

void GocatorConnectionStateTests::startTimeoutDoesNotClaimOwnership()
{
    auto fake = control();
    auto* pointer = fake.get();
    pointer->startTimeout = true;
    gocator::GocatorConnection connection(config(), std::move(fake));
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::StartUncertain);
    QCOMPARE(pointer->starts, 1);
    QCOMPARE(connection.tryStop(), gocator::GocatorStopResult::NotOwned);
    QCOMPARE(pointer->stops, 0);
}

void GocatorConnectionStateTests::conflictDoesNotStart()
{
    auto fake = control();
    auto* pointer = fake.get();
    pointer->state = GoPxLSdk::GoSystem::State::Conflict;
    gocator::GocatorConnection connection(config(), std::move(fake));
    QVERIFY_EXCEPTION_THROWN(connection.isRunning(), std::runtime_error);
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::StateUnknown);
    QCOMPARE(pointer->starts, 0);
}

void GocatorConnectionStateTests::stopTimeoutRetainsOwnershipAndBlocksAttach()
{
    auto fake = control();
    auto* pointer = fake.get();
    gocator::GocatorConnection connection(config(), std::move(fake));
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::Started);
    pointer->stopTimeout = true;
    QCOMPARE(connection.tryStop(), gocator::GocatorStopResult::Uncertain);
    QCOMPARE(pointer->stops, 1);
    pointer->stopTimeout = false;
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::PriorStopUncertain);
    QVERIFY_EXCEPTION_THROWN(connection.attachToRunning(), std::runtime_error);
    QCOMPARE(pointer->starts, 1);
    QCOMPARE(pointer->stops, 1);
    connection.disconnect();
    QCOMPARE(pointer->stops, 1);
}

void GocatorConnectionStateTests::uncertainStopClearsOnlyAfterObservedStop()
{
    auto fake = control();
    auto* pointer = fake.get();
    gocator::GocatorConnection connection(config(), std::move(fake));
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::Started);
    pointer->stopTimeout = true;
    QCOMPARE(connection.tryStop(), gocator::GocatorStopResult::Uncertain);
    pointer->stopTimeout = false;
    QCOMPARE(connection.tryStop(), gocator::GocatorStopResult::Uncertain);
    QCOMPARE(pointer->stops, 1);
    pointer->state = GoPxLSdk::GoSystem::State::Conflict;
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::PriorStopUncertain);
    QCOMPARE(pointer->starts, 1);
    pointer->state = GoPxLSdk::GoSystem::State::Ready;
    QCOMPARE(connection.tryStart(), gocator::GocatorStartResult::Started);
    QCOMPARE(pointer->starts, 2);
}

void GocatorConnectionStateTests::attachNeverStarts()
{
    auto fake = control();
    auto* pointer = fake.get();
    pointer->state = GoPxLSdk::GoSystem::State::Running;
    gocator::GocatorConnection connection(config(), std::move(fake));
    connection.attachToRunning();
    QCOMPARE(pointer->starts, 0);
    pointer->state = GoPxLSdk::GoSystem::State::Ready;
    QVERIFY_EXCEPTION_THROWN(connection.attachToRunning(), std::runtime_error);
    QCOMPARE(pointer->starts, 0);
}

void GocatorConnectionStateTests::attachedReplayIsNeverStopped()
{
    auto fake = control();
    auto* pointer = fake.get();
    pointer->state = GoPxLSdk::GoSystem::State::Running;
    gocator::GocatorConnection connection(config(), std::move(fake));
    connection.attachToRunning();
    QCOMPARE(connection.tryStop(), gocator::GocatorStopResult::NotOwned);
    connection.stopNoThrow();
    connection.disconnect();
    QCOMPARE(pointer->stops, 0);
}

void GocatorConnectionStateTests::receiveCallbackControlReturns_data()
{
    QTest::addColumn<QString>("action");
    QTest::newRow("stop") << QStringLiteral("stop");
    QTest::newRow("close-checked") << QStringLiteral("close-checked");
    QTest::newRow("close-default") << QStringLiteral("close-default");
    QTest::newRow("external-stop") << QStringLiteral("external-stop");
}

void GocatorConnectionStateTests::receiveCallbackControlReturns()
{
    QFETCH(QString, action);
    constexpr auto childFlag = "PLAYGROUND_GOCATOR_RECEIVE_CALLBACK_TEST_CHILD";
    constexpr auto entered = "GOCATOR_RECEIVE_CALLBACK_ENTERED";
    constexpr auto left = "GOCATOR_RECEIVE_CALLBACK_LEFT";
    if (qEnvironmentVariableIsSet(childFlag)) {
        const bool external = action == QStringLiteral("external-stop");
        const bool stop = action == QStringLiteral("stop");
        const bool checked = action == QStringLiteral("close-checked");
        std::vector<Gocator::Status> terminal;
        std::vector<std::size_t> frameSequences;
        QString controlError;
        QString nestedControlError;
        bool otherStopped = false;
        bool externalStopEntered = false;
        // The parent reads the child's output, the refusal of close() included.
        Gocator::setLog([](const std::string& message, bool) { std::fprintf(stderr, "%s\n", message.c_str()); });
        Gocator gocator;
        Gocator other;
        std::future<void> externalStop;
        const auto statusObserver = gocator.registerStatusCallback([&](Gocator::Status status, bool on) {
            if (!on && (status == Gocator::ConnectionStatus || status == Gocator::GrabbingStatus))
                terminal.push_back(status);
        });
        gocator.notifyStatusForTest(Gocator::ConnectionStatus, true);
        gocator.notifyStatusForTest(Gocator::GrabbingStatus, true);
        other.notifyStatusForTest(Gocator::GrabbingStatus, true);
        const auto nestedObserver = other.registerGrabCallback([&](const GoPxLSdk::GoDataSet&, std::size_t) {
            try { gocator.stop(); }
            catch (const std::logic_error& error) { nestedControlError = QString::fromUtf8(error.what()); }
        });
        const auto observer = gocator.registerGrabCallback([&](const GoPxLSdk::GoDataSet& dataSet, std::size_t seq) {
            frameSequences.push_back(seq);
            if (seq != 0) return;
            std::fprintf(stderr, "%s\n", entered);
            std::fflush(stderr);
            if (external) {
                externalStop = std::async(std::launch::async, [&] { gocator.stop(); });
                static_cast<void>(QTest::qWaitFor([&] {
                    return !gocator.isGrabbing() ||
                        externalStop.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                }, 2000));
                externalStopEntered = !gocator.isGrabbing();
                std::fprintf(stderr, "%s\n", left);
                std::fflush(stderr);
                return;
            }
            try {
                if (stop) gocator.stop();
                else if (checked) gocator.close(true);
                else gocator.close();
            } catch (const std::logic_error& error) {
                controlError = QString::fromUtf8(error.what());
            } catch (const std::exception& error) {
                controlError = QStringLiteral("unexpected exception: ") + QString::fromUtf8(error.what());
            }
            std::fprintf(stderr, "GOCATOR_RECEIVE_RESULT grabbing=%d opened=%d error=%s\n",
                         int(gocator.isGrabbing()), int(gocator.isOpened()), qPrintable(controlError));
            if (stop) other.receiveDataForTest(dataSet);
            // A callback for one receiver does not forbid control of another receiver.
            other.stop();
            otherStopped = !other.isGrabbing();
            std::fprintf(stderr, "%s\n", left);
            std::fflush(stderr);
            throw std::runtime_error("synthetic callback unwind");
        });
        GoPxLSdk::GoDataSet dataSet;
        gocator.receiveDataForTest(dataSet);
        if (external) {
            QVERIFY(externalStop.valid());
            QVERIFY(externalStopEntered);
            externalStop.get();
            QVERIFY(!gocator.isGrabbing());
        } else {
            if (stop || checked) {
                QCOMPARE(controlError, stop
                    ? QStringLiteral("Gocator::stop() cannot be called from its grab callback.")
                    : QStringLiteral("Gocator::close() cannot be called from its grab callback."));
                if (stop) QCOMPARE(nestedControlError, controlError);
            } else {
                QVERIFY2(controlError.isEmpty(), qPrintable(controlError));
            }
            QVERIFY(otherStopped);
            QVERIFY(gocator.isOpened());
            QVERIFY(gocator.isGrabbing());
            QVERIFY(terminal.empty());
            // The refused control must not mark the synthetic run stopped or skip its next frame.
            gocator.receiveDataForTest(dataSet);
            QCOMPARE(frameSequences, (std::vector<std::size_t>{0, 1}));
            QCOMPARE(gocator.runtimeDiagnostics().failed, std::uint64_t{1});
        }
        QVERIFY(gocator.deregisterGrabCallback(observer));
        QVERIFY(other.deregisterGrabCallback(nestedObserver));

        // Once the callback unwinds, ordinary lifecycle calls stay synchronous and idempotent.
        if (stop || external) {
            gocator.stop();
            QCOMPARE(terminal, (std::vector<Gocator::Status>{Gocator::GrabbingStatus}));
        }
        gocator.close(true);
        gocator.close();
        QVERIFY(!gocator.isGrabbing());
        QVERIFY(!gocator.isOpened());
        const auto expected = stop || external
            ? std::vector<Gocator::Status>{Gocator::GrabbingStatus, Gocator::ConnectionStatus}
            : std::vector<Gocator::Status>{Gocator::ConnectionStatus, Gocator::GrabbingStatus};
        QCOMPARE(terminal, expected);
        QVERIFY(gocator.deregisterStatusCallback(statusObserver));
        return;
    }

    // A self-lock must fail this row without hanging CTest or another test case.
    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QLatin1String(childFlag), QStringLiteral("1"));
    child.setProcessEnvironment(environment);
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(),
        {QStringLiteral("receiveCallbackControlReturns:") + action,
         QStringLiteral("-o"), QStringLiteral("-,txt")});
    QVERIFY2(child.waitForStarted(5000), qPrintable(child.errorString()));
    if (!child.waitForFinished(5000)) {
        child.kill();
        QVERIFY2(child.waitForFinished(3000) || child.state() == QProcess::NotRunning,
                 "could not reap the receive callback test child");
        const auto output = child.readAll();
        if (!output.contains(entered)) QFAIL("test child never entered the receive callback");
        if (output.contains(left)) QFAIL("test child stopped after the receive callback returned");
        QFAIL("stop/close did not return inside the receive callback");
    }
    const auto output = child.readAll();
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QVERIFY2(child.exitCode() == 0, output.constData());
    QVERIFY2(output.contains(entered), output.constData());
    QVERIFY2(output.contains(left), output.constData());
    if (action == QStringLiteral("close-default"))
        QCOMPARE(output.count("Gocator::close() cannot be called from its grab callback."), qsizetype{1});
}


void GocatorConnectionStateTests::silentControlPortFailsWithinLimit()
{
    // 192.0.2.1 is TEST-NET-1 (documentation range, RFC 5737): nothing answers there in a
    // conforming network. Some sandboxes answer with an immediate ICMP error instead of
    // silence; either way the probe must finish on its own 5 s bound (the vendor Connect()
    // behind it has no timeout parameter) and name the target. The 15 s bound leaves
    // headroom for slow container networks.
    const auto start = std::chrono::steady_clock::now();
    try {
        gocator::ensureControlPortReachable("192.0.2.1", gocator::kDefaultControlPort);
        QFAIL("a silent address must not pass the probe");
    } catch (const std::runtime_error& e) {
        const std::string message = e.what();
        QVERIFY(message.find("192.0.2.1:3600") != std::string::npos);
        QVERIFY(message.find("No Gocator answered at") == 0);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start).count();
    QVERIFY(elapsed < 15);
}

void GocatorConnectionStateTests::refusedLocalPortFailsFast()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    const auto port = server.serverPort();
    server.close();

    const auto start = std::chrono::steady_clock::now();
    try {
        gocator::ensureControlPortReachable("127.0.0.1", static_cast<std::uint16_t>(port));
        QFAIL("a refused port must not pass the probe");
    } catch (const std::runtime_error& e) {
        QVERIFY(std::string(e.what()).find("127.0.0.1:" + std::to_string(port)) != std::string::npos);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start).count();
    QVERIFY(elapsed < 5);
}

void GocatorConnectionStateTests::listeningLocalPortPasses()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    const auto start = std::chrono::steady_clock::now();
    gocator::ensureControlPortReachable("127.0.0.1", static_cast<std::uint16_t>(server.serverPort()));
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start).count();
    QVERIFY(elapsed < 5);
}

void GocatorConnectionStateTests::invalidAddressFailsImmediately()
{
    const auto start = std::chrono::steady_clock::now();
    try {
        gocator::ensureControlPortReachable("not-an-ip", gocator::kDefaultControlPort);
        QFAIL("invalid address text must fail");
    } catch (const std::invalid_argument& e) {
        QCOMPARE(std::string(e.what()), std::string("Invalid Gocator IP address: not-an-ip"));
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start).count();
    QVERIFY(elapsed < 5);
}

void GocatorConnectionStateTests::connectToSilentAddressDoesNotHang()
{
    // Through the production path: connect() must fail in the probe, because the vendor
    // Connect() behind it has no timeout parameter for the caller to bound.
    gocator::GocatorConnectionConfig silent;
    silent.address = "192.0.2.1";
    const auto start = std::chrono::steady_clock::now();
    try {
        gocator::GocatorConnection connection(silent);
        connection.connect();
        QFAIL("connect to a silent address must fail");
    } catch (const std::runtime_error& e) {
        QVERIFY(std::string(e.what()).find("192.0.2.1:3600") != std::string::npos);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - start).count();
    QVERIFY(elapsed < 15);
}

void GocatorConnectionStateTests::onlyUnreturnedFailuresReachTheLog()
{
    std::vector<std::pair<std::string, bool>> messages;
    Gocator::setLog([&](const std::string& message, const bool warning) {
        messages.emplace_back(message, warning);
    });
    {
        Gocator sensor;
        // These refusals come back to the caller, so the log stays quiet.
        std::string error;
        QVERIFY(!sensor.open("not-an-address", &error));
        QVERIFY(!error.empty());
        QVERIFY(!sensor.grab());
        const auto written = sensor.setExposureUs(100);
        QVERIFY(!written.applied && !written.error.empty());
        QVERIFY(messages.empty());

        // Nobody receives what a status callback throws.
        sensor.registerStatusCallback([](Gocator::Status, bool) { throw std::runtime_error("observer"); });
        QVERIFY(sensor.tryBeginControl());
        sensor.endControl();
    }
    Gocator::setLog({});
    QCOMPARE(messages.size(), std::size_t{2});
    QVERIFY(messages.front().second);
    QVERIFY(messages.front().first.find("observer") != std::string::npos);
    Gocator::syslog("dropped without a receiver", true);
    QCOMPARE(messages.size(), std::size_t{2});
}

QTEST_GUILESS_MAIN(GocatorConnectionStateTests)
#include "GocatorConnectionStateTests.moc"
