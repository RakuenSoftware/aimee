/* kb_bedrock_egress_internal.h: private helpers shared between kb_bedrock_egress.c
 * and kb_bedrock_egress_parse.c. */
#ifndef KB_BEDROCK_EGRESS_INTERNAL_H
#define KB_BEDROCK_EGRESS_INTERNAL_H

#include "cJSON.h"

#include <stddef.h>

#define KB_JSON_NODE_MAX  16384U
#define KB_JSON_DEPTH_MAX 64U

int kb_bedrock_ascii_safe(const char *s, size_t max, int empty);
int kb_bedrock_json_unique_keys(const cJSON *j);
int kb_bedrock_json_children_fit(const cJSON *j, size_t remaining);

#endif /* KB_BEDROCK_EGRESS_INTERNAL_H */
