#ifndef VARLED_ADS_BRIDGE_H
#define VARLED_ADS_BRIDGE_H
#include "varled.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct VLBridge VLBridge;

/* Start the "post office": one thread that (a) forwards changes of PUBLISH-flagged
 * variables to ADS region `ads_id` as SET messages (to = peer_ads_addr, from =
 * my_ads_addr) and (b) applies SET messages addressed to my_ads_addr to VarLed.
 * `v` MUST be a handle dedicated to the bridge (its own VarLed_Attach): the handle's
 * attach id is the bridge's identity, and writes carrying it are never re-published.
 * The ADS region must already exist and this process must have called ADS_Attach/Create. */
int  VLBridge_Start(VarLed *v, int64_t ads_id, uint8_t my_ads_addr, uint8_t peer_ads_addr,
                    uint32_t poll_us, VLBridge **out);
void VLBridge_Stop(VLBridge *b);

#ifdef __cplusplus
}
#endif
#endif
