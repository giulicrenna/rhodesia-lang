/**
 * @file Concurrency.hpp
 * @brief Threads for Rhodesia code.
 *
 * One lock guards the interpreter: only its holder runs Rhodesia code, and it
 * is released while a task waits for the network or sleeps. Scripts therefore
 * switch between tasks only at blocking calls, never in the middle of a
 * statement.
 */
#ifndef RHODESIA_CONCURRENCY_HPP
#define RHODESIA_CONCURRENCY_HPP

#include "RhoValue.hpp"
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace Rhodesia::concurrency {

using Task = std::function<void()>;

/**
 * Provided by the running engine: builds a task that calls fn(args) on an
 * interpreter of its own, sharing the globals.
 */
using Forker = std::function<Task(const RhoValue& fn, std::vector<RhoValue> args)>;

/** Provided by the running engine: calls fn(args) on this thread, for builtins. */
using Caller = std::function<RhoValue(const RhoValue& fn, const std::vector<RhoValue>& args)>;

/** Tasks started by one thread that are still running. */
struct Group {
    std::mutex mutex;
    std::condition_variable finished;
    int active = 0;
};

inline std::mutex& interpreterLock() {
    static std::mutex lock;
    return lock;
}

inline thread_local bool holdsLock = false;
inline thread_local Forker forker;
inline thread_local Caller caller;
inline thread_local std::shared_ptr<Group> group = std::make_shared<Group>();

/** Releases the interpreter lock around a blocking call. */
class Unlocked {
public:
    Unlocked() : released_(holdsLock) {
        if (!released_) return;
        holdsLock = false;
        interpreterLock().unlock();
    }
    ~Unlocked() {
        if (!released_) return;
        interpreterLock().lock();
        holdsLock = true;
    }
    Unlocked(const Unlocked&) = delete;
    Unlocked& operator=(const Unlocked&) = delete;

private:
    bool released_;
};

inline int activeTasks() {
    std::lock_guard<std::mutex> lock(group->mutex);
    return group->active;
}

/** Waits until at most `limit` of the tasks started by this thread are running. */
inline void join(int limit = 0) {
    Unlocked unlocked;
    const std::shared_ptr<Group> own = group;
    std::unique_lock<std::mutex> lock(own->mutex);
    own->finished.wait(lock, [&] { return own->active <= limit; });
}

inline void spawn(Task task) {
    // Scripts without tasks never touch the lock
    if (!holdsLock) {
        interpreterLock().lock();
        holdsLock = true;
    }
    const std::shared_ptr<Group> parent = group;
    {
        std::lock_guard<std::mutex> lock(parent->mutex);
        ++parent->active;
    }
    auto finish = [parent] {
        {
            std::lock_guard<std::mutex> lock(parent->mutex);
            --parent->active;
        }
        parent->finished.notify_all();
    };
    try {
        std::thread([finish, task = std::move(task)]() mutable {
            interpreterLock().lock();
            holdsLock = true;
            try {
                task();
            } catch (const std::exception& error) {
                std::cerr << "Error in thread: " << error.what() << std::endl;
            }
            join();
            task = nullptr;  // frees interpreter values while the lock is held
            holdsLock = false;
            interpreterLock().unlock();
            finish();
        }).detach();
    } catch (...) {
        finish();
        throw;
    }
}

/** Runs a program (or a nested one, for include) and waits for its tasks. */
template <class Run>
RhoValue runProgram(Forker programForker, Caller programCaller, Run run) {
    const bool outermost = !forker;
    Forker previous = std::exchange(forker, std::move(programForker));
    Caller previousCaller = std::exchange(caller, std::move(programCaller));
    try {
        RhoValue result = run();
        if (outermost) join();
        forker = std::move(previous);
        caller = std::move(previousCaller);
        return result;
    } catch (const std::exception& error) {
        forker = std::move(previous);
        caller = std::move(previousCaller);
        // Running tasks would outlive the program they are executing
        if (outermost && activeTasks() > 0) {
            std::cerr << "Error: " << error.what() << std::endl;
            std::_Exit(1);
        }
        throw;
    }
}

}  // namespace Rhodesia::concurrency

#endif  // RHODESIA_CONCURRENCY_HPP
