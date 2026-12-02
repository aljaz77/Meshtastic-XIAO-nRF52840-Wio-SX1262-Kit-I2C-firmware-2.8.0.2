/**
 * Remote settings for the BQ25798 solar charger, as text commands in a direct message:
 *
 *   bq status            readings and the settings in force
 *   bq ichg 1200         charge current, mA          bq vreg 4100      charge voltage, mV
 *   bq iin 1000          max panel current, mA       bq vsysmin 3300   minimum system voltage, mV
 *   bq mppt on|off       solar MPPT                  bq reset          back to the firmware defaults
 *   bq help
 *
 * Changes are applied at once and saved to flash (BQ25798Settings.h / BQ25798Storage.h).
 *
 * Who may use it: exactly the senders Meshtastic accepts for remote administration, i.e. a
 * PKI-encrypted DM from a node whose public key is in this node's Security -> Admin keys
 * (same check as upstream's DMShellModule). Anything else is left alone and shows up as a
 * normal text message. The reply goes back as a PKI-encrypted DM.
 *
 * Build flag: BQ25798_REMOTE_COMMANDS=0 leaves it out.
 */
#include "configuration.h"
#include "modules/BQ25798Module.h"

#ifndef BQ25798_REMOTE_COMMANDS
#define BQ25798_REMOTE_COMMANDS 1
#endif

#if BQ25798_REMOTE_COMMANDS && !(MESHTASTIC_EXCLUDE_PKI)

#include "AdminKeys.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "SinglePortModule.h"
#include "mesh/MeshTypes.h"
#include "power/BQ25798Remote.h"
#include "power/BQ25798Settings.h"
#include "power/BQ25798Telemetry.h"

#include <string.h>

class BQ25798Module : public SinglePortModule
{
  public:
    BQ25798Module() : SinglePortModule("bq25798", meshtastic_PortNum_TEXT_MESSAGE_APP) {}

  protected:
    bool wantPacket(const meshtastic_MeshPacket *p) override
    {
        // Direct messages to this node only; never our own messages
        return p && p->decoded.portnum == ourPortNum && isToUs(p) && !isBroadcast(p->to) && !isFromUs(p);
    }

    ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override
    {
        char text[sizeof(mp.decoded.payload.bytes) + 1];
        size_t n = mp.decoded.payload.size;
        if (n > sizeof(text) - 1)
            n = sizeof(text) - 1;
        memcpy(text, mp.decoded.payload.bytes, n);
        text[n] = '\0';

        if (!bq25798::isCommandText(text))
            return ProcessMessage::CONTINUE;

        if (!isAuthorized(mp)) {
            LOG_WARN("BQ25798: ignored a bq command from 0x%08x (not PKI-encrypted from an admin key)", mp.from);
            return ProcessMessage::CONTINUE;
        }

        LOG_INFO("BQ25798: remote command from 0x%08x: %s", mp.from, text);
        char reply[200];
        if (!bq25798HandleCommand(text, reply, sizeof(reply)))
            return ProcessMessage::CONTINUE;
        sendReply(mp, reply);
        return ProcessMessage::STOP; // handled: no other module needs to act on it
    }

  private:
    /// Same rule as upstream DMShellModule::isAuthorizedPacket(): a remote admin only.
    /// from == 0 (a local app) proves nothing, and the legacy admin channel is not accepted.
    static bool isAuthorized(const meshtastic_MeshPacket &mp)
    {
        return mp.from != 0 && mp.pki_encrypted && AdminKeys::isAuthorized(mp.public_key.bytes);
    }

    void sendReply(const meshtastic_MeshPacket &rx, const char *text)
    {
        meshtastic_MeshPacket *p = allocDataPacket();
        if (!p)
            return;
        p->to = rx.from;
        p->channel = rx.channel;
        p->pki_encrypted = true; // the reply carries settings and readings: never in the clear
        p->want_ack = true;
        p->decoded.want_response = false;
        p->decoded.reply_id = rx.id;
        size_t len = strlen(text);
        if (len > sizeof(p->decoded.payload.bytes))
            len = sizeof(p->decoded.payload.bytes);
        p->decoded.payload.size = len;
        memcpy(p->decoded.payload.bytes, text, len);
        service->sendToMesh(p);
    }
};

void bq25798SetupModule()
{
    if (!bq25798HasTelemetry()) // true once the charger was found at boot
        return;
    new BQ25798Module();
    LOG_INFO("BQ25798: remote settings enabled (bq commands by DM from %u admin key(s))", (unsigned)AdminKeys::count());
}

#else

void bq25798SetupModule() {}

#endif
