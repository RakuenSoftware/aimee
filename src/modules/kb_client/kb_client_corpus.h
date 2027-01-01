/* kb_client_corpus.h: corpus processing pipeline HTTP client declarations.
 * Kept separate from kb_client.h (which the vendored aims-memory bundle pins). */
#ifndef AIMEE_KB_CLIENT_CORPUS_H
#define AIMEE_KB_CLIENT_CORPUS_H

char *kb_client_corpus_pipeline_status_json(void);
char *kb_client_corpus_pipeline_drain_json(int limit);

#endif /* AIMEE_KB_CLIENT_CORPUS_H */
