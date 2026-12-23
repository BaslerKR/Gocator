#include "Internal/GocatorOutputPreparation.h"

#include <QtTest/QtTest>
#include <stdexcept>
#include <vector>

class GocatorOutputPreparationTests final : public QObject {
    Q_OBJECT
private slots:
    void stageFailuresAndContinuation_data();
    void stageFailuresAndContinuation();
    void removeFailureIsTolerated();
    void liveSourceUsesObservedMode();
    void unavailableScanModeCannotReachOutputMutation();
};

void GocatorOutputPreparationTests::stageFailuresAndContinuation_data()
{
    QTest::addColumn<int>("failure");
    QTest::newRow("success") << -1;
    QTest::newRow("prepare") << 0;
    QTest::newRow("enable") << 1;
    QTest::newRow("register") << 2;
}

void GocatorOutputPreparationTests::stageFailuresAndContinuation()
{
    QFETCH(int, failure);
    std::vector<gocator::OutputPreparationFailure> observations;
    QStringList steps;
    const auto run = [failure, &steps](int stage, const char* name) {
        steps.append(QString::fromLatin1(name));
        if (failure == stage) throw std::runtime_error("private detail");
    };
    gocator::prepareOutput([&] { run(0, "prepare"); }, [&] { run(1, "enable"); },
        [&] { steps.append("remove"); }, [&] { run(2, "register"); },
        [&](auto stage) { observations.push_back(stage); });
    steps.append("continue"); // The caller proceeds to its existing GDP/start sequence.
    const auto expected = failure == 0 ? QStringList{"prepare", "continue"}
        : failure == 1 ? QStringList{"prepare", "enable", "continue"}
        : QStringList{"prepare", "enable", "remove", "register", "continue"};
    QCOMPARE(steps, expected);
    QCOMPARE(int(observations.size()), failure < 0 ? 0 : 1);
    if (failure >= 0) QCOMPARE(int(observations.front()), failure);
}

void GocatorOutputPreparationTests::removeFailureIsTolerated()
{
    int observed = 0;
    bool registered = false;
    gocator::prepareOutput(
        [] {},
        [] {}, [] { throw std::runtime_error("remove failed"); },
        [&] { registered = true; }, [&](auto) { ++observed; });
    QVERIFY(registered);
    QCOMPARE(observed, 0);
}

void GocatorOutputPreparationTests::liveSourceUsesObservedMode()
{
    QCOMPARE(gocator::readLiveOutputSource("engine", [] { return 2; }),
        std::string("scan:engine:scanner-0:topUniformProfile"));
    QCOMPARE(gocator::readLiveOutputSource("engine", [] { return 3; }),
        std::string("scan:engine:scanner-0:topUniformSurface"));
    QCOMPARE(gocator::readLiveOutputSource("LMIConfocalLineProfiler", [] { return 3; }),
        std::string("scan:LMIConfocalLineProfiler:scanner-0:topUniformSurfaceLayer0"));
}

void GocatorOutputPreparationTests::unavailableScanModeCannotReachOutputMutation()
{
    int reads = 0;
    bool mutated = false;
    const auto prepare = [&] {
        const auto source = gocator::readLiveOutputSource("engine", [&]() -> int {
            ++reads;
            throw std::runtime_error("scanMode unavailable");
        });
        mutated = !source.empty();
    };
    QVERIFY_EXCEPTION_THROWN(prepare(), std::runtime_error);
    QCOMPARE(reads, 1);
    QVERIFY(!mutated);
}

QTEST_APPLESS_MAIN(GocatorOutputPreparationTests)
#include "GocatorOutputPreparationTests.moc"
