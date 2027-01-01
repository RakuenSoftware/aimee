/* kb_http_pipeline.h: ingest, pipeline, queue, jobs, entities, docs,
 * review, releases, and reflection HTTP route dispatchers. */
#ifndef DEC_KB_HTTP_PIPELINE_H
#define DEC_KB_HTTP_PIPELINE_H 1

#ifdef __cplusplus
extern "C"
{
#endif

   /* Dispatch /v1/ingest, /v1/ingest/status, /v1/workers, /v1/pipeline/status,
    * /v1/corpus/pipeline/{status,drain}, and /v1/drain. Returns the HTTP status
    * when matched, or -1 if `path` is not in this family. */
   int kb_http_pipeline_route(const char *method, const char *path, const char *body,
                              const char *scope_kind, char *out_buf, int out_cap);

   /* Dispatch /v1/jobs/{id}, /v1/entities/{search,id}, /v1/docs, /v1/review,
    * /v1/releases, /v1/reflections, and /v1/feedback/in-session. Returns the
    * HTTP status when matched, or -1 if `path` is not in this family. */
   int kb_http_content_route(const char *method, const char *path, const char *query_string,
                             const char *body, int body_len, char *out_buf, int out_cap);

#ifdef __cplusplus
}
#endif

#endif /* DEC_KB_HTTP_PIPELINE_H */
