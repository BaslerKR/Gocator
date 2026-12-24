#pragma once

/**
 * @file GocatorScopeProblem.h
 * @brief Why the parameters of one scope are missing or not current, and when to read them again.
 */

#include <string>
#include <utility>

class GocatorScopeProblem final
{
public:
    /** Keeps the result of the last read; empty after a good one. True when the user has to see a change. */
    [[nodiscard]] bool update(std::string problem)
    {
        if (problem == m_problem) return false;
        m_problem = std::move(problem);
        return true;
    }

    [[nodiscard]] const std::string& text() const noexcept { return m_problem; }

    /**
     * True when the caller has to schedule the next read. The sensor sends a notification for a
     * change, not for a read that would work again, so a problem is read again until it is gone.
     * Only one read is ever scheduled.
     */
    [[nodiscard]] bool takeRetry() noexcept
    {
        if (m_problem.empty() || m_retryScheduled) return false;
        m_retryScheduled = true;
        return true;
    }

    /** The scheduled read is due. False when another read already solved the problem. */
    [[nodiscard]] bool retryDue() noexcept
    {
        m_retryScheduled = false;
        return !m_problem.empty();
    }

private:
    std::string m_problem;
    bool m_retryScheduled = false;
};
