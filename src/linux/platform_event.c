/* Thin compatibility adapter forwarding platform_event.h to ouroboros-platform. */
#include "platform_event.h"

#include <ouroboros/platform/event.h>
#include <stddef.h>

_Static_assert(sizeof(platform_evloop_t) == sizeof(ouro_evloop_t), "evloop size mismatch");
_Static_assert(PLAT_EV_IN == OURO_EV_IN && PLAT_EV_OUT == OURO_EV_OUT, "ev flags mismatch");

int platform_evloop_create(platform_evloop_t *loop)
{
   return ouro_evloop_create((ouro_evloop_t *)loop);
}

void platform_evloop_destroy(platform_evloop_t *loop)
{
   ouro_evloop_destroy((ouro_evloop_t *)loop);
}

int platform_evloop_mod(platform_evloop_t *loop, int fd, uint32_t events)
{
   return ouro_evloop_mod((ouro_evloop_t *)loop, fd, events);
}
