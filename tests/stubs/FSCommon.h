#pragma once
// In-memory stand-in for Meshtastic's filesystem (src/FSCommon.h), just enough for
// overlay/src/power/BQ25798Storage.h. Only for tests/test_bq25798.cpp.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#define FILE_O_WRITE "w"
#define FILE_O_READ "r"

struct FakeFs {
    std::map<std::string, std::vector<uint8_t>> files;
    bool failWrites = false; // SafeFile::close() reports a failed write
};
extern FakeFs fakeFs;

class File
{
  public:
    File() = default;
    File(const std::string &p, bool w) : path(p), valid(true)
    {
        if (w)
            fakeFs.files[p].clear();
    }
    explicit operator bool() const { return valid; }
    size_t read(uint8_t *buf, size_t len)
    {
        const auto &d = fakeFs.files[path];
        const size_t n = std::min(len, d.size() - pos);
        memcpy(buf, d.data() + pos, n);
        pos += n;
        return n;
    }
    void close() { valid = false; }

  private:
    std::string path;
    size_t pos = 0;
    bool valid = false;
};

struct FakeFsApi {
    bool exists(const char *p) { return fakeFs.files.count(p) != 0; }
    File open(const char *p, const char *mode)
    {
        const bool w = mode[0] == 'w';
        if (!w && !exists(p))
            return File();
        return File(p, w);
    }
    bool remove(const char *p) { return fakeFs.files.erase(p) > 0; }
    bool mkdir(const char *) { return true; }
};
extern FakeFsApi fakeFsApi;
#define FSCom fakeFsApi
