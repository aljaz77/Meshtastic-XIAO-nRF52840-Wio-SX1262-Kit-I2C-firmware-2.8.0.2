#pragma once
// Host-test stand-in for Meshtastic's concurrency::OSThread: records instances instead of
// scheduling them, so tests can run runOnce() by hand.
#include <stdint.h>
#include <vector>

namespace concurrency
{
class OSThread
{
  public:
    explicit OSThread(const char *name, uint32_t period = 0) : name(name), period(period) { all().push_back(this); }
    virtual ~OSThread() = default;
    const char *name;
    uint32_t period;
    static std::vector<OSThread *> &all()
    {
        static std::vector<OSThread *> threads;
        return threads;
    }
    int32_t runOnceForTest() { return runOnce(); }

  protected:
    virtual int32_t runOnce() = 0;
};
} // namespace concurrency
