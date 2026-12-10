/* Focused check for sent versus prepared ring-list diagnostics.
 * Compile on the Switch devkit host with the project's runtime headers. */
#include <assert.h>
#include <string.h>
#include "nvn_ring.h"

int main(void)
{
    QueueRing r;
    memset(&r, 0, sizeof(r));

    /* No submits yet: even list zero is not sent. */
    assert(!list_was_sent(&r, 0));

    /* List zero has been accepted; a newer prepared list remains unsent. */
    r.sent_valid = true;
    r.sent_seq = 0;
    assert(list_was_sent(&r, 0));
    assert(!list_was_sent(&r, 1));

    /* After the newer list is accepted it is no longer labeled unsent. */
    r.sent_seq = 1;
    assert(list_was_sent(&r, 1));
    return 0;
}
