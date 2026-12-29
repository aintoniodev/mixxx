#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

/// Runs the given function and exits the process with code 0. If the function
/// does not return in time the process exits with code 1 instead.
///
/// Only to be used within MIXXX_ASSERT_NO_DEADLOCK().
template<typename F>
[[noreturn]] void exitProcessAfter(F&& function) {
    std::thread([] {
        // Only reached on failure. Generous to tolerate busy build machines.
        std::this_thread::sleep_for(std::chrono::seconds(20));
        std::fputs("Deadlock detected\n", stderr);
        std::_Exit(1);
    }).detach();
    function();
    std::_Exit(0);
}

/// Invokes the function in a child process and fails if it does not return.
/// The deadlock of a thread cannot be resolved, i.e. running the function
/// directly would block all remaining tests.
#define MIXXX_ASSERT_NO_DEADLOCK(function)          \
    GTEST_FLAG_SET(death_test_style, "threadsafe"); \
    ASSERT_EXIT(exitProcessAfter(function), ::testing::ExitedWithCode(0), "")
