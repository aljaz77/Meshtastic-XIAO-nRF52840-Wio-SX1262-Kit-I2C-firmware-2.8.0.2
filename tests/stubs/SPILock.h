#pragma once
// Stand-in for Meshtastic's src/SPILock.h (single-threaded tests: the lock does nothing).
namespace concurrency
{
class Lock
{
  public:
    void lock() {}
    void unlock() {}
};
class LockGuard
{
  public:
    explicit LockGuard(Lock *) {}
};
} // namespace concurrency
extern concurrency::Lock *spiLock;
