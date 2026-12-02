#pragma once
/**
 * Flash storage for the BQ25798 settings changed by command (see BQ25798Settings.h for the
 * record format). Uses Meshtastic's filesystem the same way its other small settings files do:
 * SafeFile with a full atomic write (temp file, read-back check, rename) under the SPI lock.
 *
 * The host unit tests use tests/stubs/power/BQ25798Storage.h (an in-memory file) instead.
 */

#include "FSCommon.h"
#include "SPILock.h"
#include "SafeFile.h"
#include <stddef.h>
#include <stdint.h>

#define BQ25798_SETTINGS_FILE "/prefs/bq25798.bin"

/// Bytes read into buf (0 if there is no file).
inline size_t bq25798StorageLoad(uint8_t *buf, size_t len)
{
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    if (!FSCom.exists(BQ25798_SETTINGS_FILE))
        return 0;
    auto f = FSCom.open(BQ25798_SETTINGS_FILE, FILE_O_READ);
    if (!f)
        return 0;
    const size_t n = f.read(buf, len);
    f.close();
    return n;
#else
    (void)buf;
    (void)len;
    return 0;
#endif
}

inline bool bq25798StorageSave(const uint8_t *buf, size_t len)
{
#ifdef FSCom
    spiLock->lock();
    FSCom.mkdir("/prefs");
    spiLock->unlock();

    auto f = SafeFile(BQ25798_SETTINGS_FILE, true); // takes the SPI lock itself while opening/closing
    spiLock->lock();
    const bool wrote = f.write(buf, len) == len;
    spiLock->unlock();
    return f.close() && wrote;
#else
    (void)buf;
    (void)len;
    return false;
#endif
}

inline bool bq25798StorageRemove()
{
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    return !FSCom.exists(BQ25798_SETTINGS_FILE) || FSCom.remove(BQ25798_SETTINGS_FILE);
#else
    return true;
#endif
}
