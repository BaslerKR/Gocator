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
    void unusableScanModeCannotReachOutputMutation_data();
    void unusableScanModeCannotReachOutputMutation();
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
    QCOMPARE(gocator::readLiveOutputSource("LMIConfocalLineProfiler", [] { return 2; }),
        std::string("scan:LMIConfocalLineProfiler:scanner-0:topUniformProfileLayer0"));
    QCOMPARE(gocator::readLiveOutputSource("LMIConfocalLineProfiler", [] { return 3; }),
        std::string("scan:LMIConfocalLineProfiler:scanner-0:topUniformSurfaceLayer0"));
}

void GocatorOutputPreparationTests::unusableScanModeCannotReachOutputMutation_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("read-failure") << -1;
    QTest::newRow("unsupported-mode") << 1;
    QTest::newRow("unknown-mode") << 99;
}

void GocatorOutputPreparationTests::unusableScanModeCannotReachOutputMutation()
{
    QFETCH(int, mode);
    int reads = 0;
    QStringList mutations;
    std::vector<gocator::OutputPreparationFailure> observations;
    const auto prepare = [&] {
        (void)gocator::readLiveOutputSource("engine", [&]() -> int {
            ++reads;
            if (mode < 0) throw std::runtime_error("scanMode unavailable");
            return mode;
        });
    };
    gocator::prepareOutput(prepare,
        [&] { mutations.append("enable"); },
        [&] { mutations.append("remove"); },
        [&] { mutations.append("register"); },
        [&](auto stage) { observations.push_back(stage); });
    QCOMPARE(reads, 1);
    QVERIFY(mutations.empty());
    QCOMPARE(observations.size(), std::size_t{1});
    QCOMPARE(observations.front(), gocator::OutputPreparationFailure::Preparation);
}

QTEST_APPLESS_MAIN(GocatorOutputPreparationTests)
#include "GocatorOutputPreparationTests.moc"
