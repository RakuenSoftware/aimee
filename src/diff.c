/* Thin compatibility adapter forwarding diff.h to ouroboros-codec, keeping
 * only the cJSON serializer in aimee. */
#include "diff.h"

#include <ouroboros/codec/diff.h>
#include <stddef.h>

_Static_assert(sizeof(diff_hunk_t) == sizeof(ouro_diff_hunk_t), "diff_hunk_t size mismatch");
_Static_assert(sizeof(diff_result_t) == sizeof(ouro_diff_result_t), "diff_result_t size mismatch");

int diff_compute(const char *old_text, const char *new_text, diff_result_t *result)
{
   return ouro_diff_compute(old_text, new_text, (ouro_diff_result_t *)result);
}

char *diff_format_unified(const char *old_text, const char *new_text, const diff_result_t *result)
{
   return ouro_diff_format_unified(old_text, new_text, (const ouro_diff_result_t *)result);
}

char *diff_format_summary(const diff_result_t *result)
{
   return ouro_diff_format_summary((const ouro_diff_result_t *)result);
}

cJSON *diff_result_to_json(const diff_result_t *result)
{
   cJSON *j = cJSON_CreateObject();
   cJSON_AddNumberToObject(j, "additions", result->additions);
   cJSON_AddNumberToObject(j, "deletions", result->deletions);
   cJSON_AddNumberToObject(j, "hunk_count", result->hunk_count);
   cJSON_AddBoolToObject(j, "truncated", result->truncated);

   cJSON *hunks = cJSON_AddArrayToObject(j, "hunks");
   for (int i = 0; i < result->hunk_count; i++)
   {
      const diff_hunk_t *h = &result->hunks[i];
      cJSON *hj = cJSON_CreateObject();
      cJSON_AddNumberToObject(hj, "old_start", h->old_start);
      cJSON_AddNumberToObject(hj, "old_count", h->old_count);
      cJSON_AddNumberToObject(hj, "new_start", h->new_start);
      cJSON_AddNumberToObject(hj, "new_count", h->new_count);
      cJSON_AddNumberToObject(hj, "additions", h->additions);
      cJSON_AddNumberToObject(hj, "deletions", h->deletions);
      cJSON_AddItemToArray(hunks, hj);
   }

   return j;
}
