/* kb_http_maintenance.h: /v1/maintenance HTTP route handlers. */
#ifndef DEC_KB_HTTP_MAINTENANCE_H
#define DEC_KB_HTTP_MAINTENANCE_H 1

#ifdef __cplusplus
extern "C"
{
#endif

   /* Dispatch /v1/maintenance/{repair,reconcile,clear,purge-project,
    * purge-heartbeat,purge-finalize,purge-cancel}. Returns the HTTP status when
    * matched, or -1 if `path` is not a maintenance route. */
   int kb_http_maintenance_route(const char *method, const char *path, const char *body,
                                 char *out_buf, int out_cap);

#ifdef __cplusplus
}
#endif

#endif /* DEC_KB_HTTP_MAINTENANCE_H */
