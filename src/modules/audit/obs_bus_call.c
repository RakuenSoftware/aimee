/* Thin forwarder to ouro_module_client_pool_call_cancellable() in ouroboros-ring. */
#include "obs_bus_call.h"

ouro_module_call_result_t aimee_obs_module_pool_call(
    ouro_module_client_pool_t *pool, uint32_t kind, uint32_t stage, uint64_t trace,
    uint64_t deadline, const void *request, uint32_t request_len, void *response, uint32_t capacity,
    uint32_t *response_len, ouro_module_cancelled_fn cancelled, void *cancel_context)
{
   return ouro_module_client_pool_call_cancellable(pool, kind, stage, trace, deadline, request,
                                                   request_len, response, capacity, response_len,
                                                   cancelled, cancel_context);
}
