#include "Internal/GocatorConnection.h"

#include <GoPxLSdk/Def.h>
#include <GoPxLSdk/GoChannelError.h>

#include "Gocator.h"
#include <GoPxLSdk/GoDataSet.h>
#include <QProcess>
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

QTEST_GUILESS_MAIN(GocatorConnectionStateTests)
#include "GocatorConnectionStateTests.moc"
