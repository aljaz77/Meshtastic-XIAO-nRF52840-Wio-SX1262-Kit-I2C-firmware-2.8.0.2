#pragma once
// Stand-in for Meshtastic's src/SafeFile.h: the file only appears (atomically) on close().
#include "FSCommon.h"

class SafeFile
{
  public:
    explicit SafeFile(const char *filepath, bool /*fullAtomic*/ = false) : name(filepath) {}
    size_t write(const uint8_t *buf, size_t len)
    {
        data.insert(data.end(), buf, buf + len);
        return len;
    }
    bool close()
    {
        if (fakeFs.failWrites)
            return false;
        fakeFs.files[name] = data;
        return true;
    }

  private:
    std::string name;
    std::vector<uint8_t> data;
};
