// SPDX-License-Identifier: MIT
// Host-only exercise of the transport-independent SEE client used on IN2010.
#include <assert.h>
#include <stdio.h>
#include "hk_registry_read.h"
#include "see-motion.h"

int main(void)
{
    static struct ox_state state;
    struct sr_client client = {0};
    uint16_t txn = 0;
    uint8_t buffer[256] = {0};
    state.enabled = true;
    assert(ox_next(&state, &client, &txn, buffer, sizeof(buffer)) == 0);
    client.registry.lo = 1;
    state.have = 3;
    state.uid[0].lo = 42;
    state.uid[1].lo = 43;
    assert(ox_next(&state, &client, &txn, buffer, sizeof(buffer)) > 0);
    assert(txn == OX_TXN);
    state.sent |= 1;
    assert(ox_next(&state, &client, &txn, buffer, sizeof(buffer)) > 0);
    assert(txn == OX_TXN + 1);
    assert(!ox_ack(&state, &client, buffer, 3));
    ox_report(&state, &client, buffer, 0);
    assert(state.count == 0);
    puts("SEE subscription selection and short-input checks passed.");
    return 0;
}
