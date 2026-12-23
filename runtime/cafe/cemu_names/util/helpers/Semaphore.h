// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// As many may go on as were told of
class Semaphore
{
public:
    void notify() { std::lock_guard l(m_lock); m_count++; m_changed.notify_one(); }
    void wait() { std::unique_lock l(m_lock); m_changed.wait(l, [&] { return m_count > 0; }); m_count--; }
    void reset() { std::lock_guard l(m_lock); m_count = 0; }

private:
    std::mutex m_lock;
    std::condition_variable m_changed;
    int m_count = 0;
};
// Counts; waiting for it to reach something
class CounterSemaphore
{
public:
    void increment() { std::lock_guard l(m_lock); m_count++; m_changed.notify_all(); }
    void decrementWithWait() { std::unique_lock l(m_lock); m_changed.wait(l, [&] { return m_count > 0; }); m_count--; }

private:
    std::mutex m_lock;
    std::condition_variable m_changed;
    int m_count = 0;
};
// One of several states; waiting for one
template <class T>
class StateSemaphore
{
public:
    StateSemaphore(T state) : m_state(state) {}
    T getValue() { std::lock_guard l(m_lock); return m_state; }
    bool hasState(T state) { return getValue() == state; }
    void setValue(T state) { std::lock_guard l(m_lock); m_state = state; m_changed.notify_all(); }
    void waitUntilValue(T state) { std::unique_lock l(m_lock); m_changed.wait(l, [&] { return m_state == state; }); }

private:
    std::mutex m_lock;
    std::condition_variable m_changed;
    T m_state;
};
