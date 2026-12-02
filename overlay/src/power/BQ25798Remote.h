#pragma once
/**
 * Remote-settings hook for the BQ25798 solar charger (see modules/BQ25798Module.cpp).
 *
 * Defined in BQ25798BatteryLevel.h, which is compiled as part of src/Power.cpp where the
 * charger object lives; the module in its own .cpp file only passes text in and out.
 */

#include <stddef.h>

/// Run one "bq ..." text command against the charger and write the reply (always
/// NUL-terminated, at most replyLen - 1 characters). Returns false if `text` is not a bq
/// command or no charger was found, so the caller lets other modules handle the message.
bool bq25798HandleCommand(const char *text, char *reply, size_t replyLen);
