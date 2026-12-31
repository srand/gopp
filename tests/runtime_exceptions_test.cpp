// Fibers that are switched out while they handle an exception, or while one
// unwinds them. The C++ runtime keeps those exceptions for each thread, and
// a fiber takes its own along (mcall, src/runtime/proc.cpp).
#include <gopp/runtime.hpp>
#include <gopp/sync.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <exception>
#include <string>
#include <utility>

using namespace gopp;

namespace {

struct failure {
    std::string text;
    int* destroyed;
    failure(std::string t, int* d) : text(std::move(t)), destroyed(d) {}
    failure(const failure&) = default;
    ~failure() { ++*destroyed; }
};

template <typename F>
void onFibers(F f) {
    sync::WaitGroup wg;
    for (int i = 0; i < 32; i++) {
        wg.Go([&f, i] {
            for (int r = 0; r < 500; r++) f("the failure of fiber " + std::to_string(i) + ", round " + std::to_string(r));
        });
    }
    wg.Wait();
}

}  // namespace

// The exception lives as long as its handler, whatever other fibers throw
// and catch on the thread meanwhile, and on whichever thread it ends.
TEST(RuntimeExceptions, AFiberSwitchedOutInAHandlerKeepsItsException) {
    std::atomic<int> early{0}, wrong{0}, late{0};
    onFibers([&](const std::string& text) {
        int destroyed = 0;
        try {
            throw failure(text, &destroyed);
        } catch (const failure& e) {
            runtime::Gosched();
            if (destroyed != 0) early++;
            else if (e.text != text) wrong++;
        }
        if (destroyed != 1) late++;
    });
    EXPECT_EQ(early.load(), 0) << "exceptions destroyed while their handlers ran";
    EXPECT_EQ(wrong.load(), 0);
    EXPECT_EQ(late.load(), 0) << "exceptions not destroyed once by the end of their handlers";
}

TEST(RuntimeExceptions, AFiberSwitchedOutInAHandlerThrowsItsOwnAgain) {
    std::atomic<int> wrong{0};
    onFibers([&](const std::string& text) {
        int destroyed = 0;
        try {
            try {
                throw failure(text, &destroyed);
            } catch (...) {
                runtime::Gosched();
                // Without its exception, throw; would end the program.
                if (std::current_exception()) throw;
                wrong++;
            }
        } catch (const failure& e) {
            if (destroyed != 0 || e.text != text) wrong++;
        }
    });
    EXPECT_EQ(wrong.load(), 0);
}

// A destructor that waits while an exception unwinds its fiber.
TEST(RuntimeExceptions, AFiberSwitchedOutWhileUnwindingKeepsItsCount) {
    std::atomic<int> wrong{0};
    struct waits {
        std::atomic<int>& wrong;
        ~waits() {
            if (std::uncaught_exceptions() != 1) wrong++;
            runtime::Gosched();
            if (std::uncaught_exceptions() != 1) wrong++;
        }
    };
    onFibers([&](const std::string& text) {
        int destroyed = 0;
        try {
            waits w{wrong};
            throw failure(text, &destroyed);
        } catch (const failure& e) {
            if (e.text != text) wrong++;
        }
        if (std::uncaught_exceptions() != 0) wrong++;
    });
    EXPECT_EQ(wrong.load(), 0);
}
