/* learning_attribution.c: measured credit for a capability (S2).
 *
 * See docs/proposals/pending/recursive-self-improvement-closing-the-loops.md */

#include <aimee/learning/attribution.h>
#include <aimee/learning/module_api.h>

#include "cJSON.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static learning_attribution_provider_fn g_attribution_provider;

void learning_attribution_register_provider(learning_attribution_provider_fn fn)
{
   g_attribution_provider = fn;
}

static int learning_attribution_compute_via_module(const learning_ablation_cell_t *cells, int n,
                                                   learning_attribution_t *out, int max)
{
   if (!g_attribution_provider)
      return -1;
   cJSON *req = cJSON_CreateObject();
   cJSON *arr = req ? cJSON_AddArrayToObject(req, "cells") : NULL;
   if (!req || !arr)
   {
      cJSON_Delete(req);
      return -1;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddNumberToObject(req, "max", max);
   for (int i = 0; i < n; i++)
   {
      cJSON *item = cJSON_CreateObject();
      if (!item)
      {
         cJSON_Delete(req);
         return -1;
      }
      cJSON_AddStringToObject(item, "task_name", cells[i].task_name);
      cJSON_AddStringToObject(item, "ablation", cells[i].ablation);
      cJSON_AddNumberToObject(item, "passed", cells[i].passed);
      cJSON_AddNumberToObject(item, "total", cells[i].total);
      cJSON_AddItemToArray(arr, item);
   }
   char *req_str = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!req_str)
      return -1;

   char *resp_str = NULL;
   int rc = g_attribution_provider(req_str, &resp_str);
   free(req_str);
   if (rc != 0 || !resp_str)
   {
      free(resp_str);
      return -1;
   }

   cJSON *resp = cJSON_Parse(resp_str);
   free(resp_str);
   if (!resp || !cJSON_IsObject(resp))
   {
      cJSON_Delete(resp);
      return -1;
   }
   cJSON *ver = cJSON_GetObjectItemCaseSensitive(resp, "version");
   cJSON *arms = cJSON_GetObjectItemCaseSensitive(resp, "arms");
   if (!cJSON_IsNumber(ver) || (int)ver->valuedouble != 1 || !cJSON_IsArray(arms))
   {
      cJSON_Delete(resp);
      return -1;
   }

   int written = 0;
   cJSON *entry = NULL;
   cJSON_ArrayForEach(entry, arms)
   {
      if (written >= max)
         break;
      if (!cJSON_IsObject(entry))
         continue;
      memset(&out[written], 0, sizeof(out[written]));
      cJSON *ab = cJSON_GetObjectItemCaseSensitive(entry, "ablation");
      cJSON *tc = cJSON_GetObjectItemCaseSensitive(entry, "tasks_compared");
      cJSON *bp = cJSON_GetObjectItemCaseSensitive(entry, "baseline_passed");
      cJSON *ap = cJSON_GetObjectItemCaseSensitive(entry, "arm_passed");
      cJSON *dl = cJSON_GetObjectItemCaseSensitive(entry, "delta");
      cJSON *at = cJSON_GetObjectItemCaseSensitive(entry, "attributable");
      if (cJSON_IsString(ab) && ab->valuestring)
         snprintf(out[written].ablation, sizeof(out[written].ablation), "%s", ab->valuestring);
      out[written].tasks_compared = cJSON_IsNumber(tc) ? (int)tc->valuedouble : 0;
      out[written].baseline_passed = cJSON_IsNumber(bp) ? (int)bp->valuedouble : 0;
      out[written].arm_passed = cJSON_IsNumber(ap) ? (int)ap->valuedouble : 0;
      out[written].delta = cJSON_IsNumber(dl) ? dl->valuedouble : 0.0;
      out[written].attributable = cJSON_IsTrue(at) ? 1 : 0;
      written++;
   }
   cJSON_Delete(resp);
   return written;
}

/* Tasks a single attribution pass will pair. The grid is per-task-per-arm, so
 * this bounds work, not correctness: beyond it the pairing simply stops
 * growing, which can only shrink a claim, never inflate one. */
#define ATTRIBUTION_MAX_TASKS 512

/* A cell's pass rate. Tasks are usually run once per arm, but `--runs N`
 * repeats them, so this is a rate rather than a boolean. */
static double cell_rate(const learning_ablation_cell_t *c)
{
   return c->total > 0 ? (double)c->passed / (double)c->total : 0.0;
}

static const learning_ablation_cell_t *find_cell(const learning_ablation_cell_t *cells, int n,
                                                 const char *task, const char *ablation)
{
   for (int i = 0; i < n; i++)
      if (strcmp(cells[i].task_name, task) == 0 && strcmp(cells[i].ablation, ablation) == 0)
         return &cells[i];
   return NULL;
}

static int arm_index(learning_attribution_t *out, int count, const char *ablation)
{
   for (int i = 0; i < count; i++)
      if (strcmp(out[i].ablation, ablation) == 0)
         return i;
   return -1;
}

int learning_attribution_compute(const learning_ablation_cell_t *cells, int n,
                                 learning_attribution_t *out, int max)
{
   if (!cells || n < 0 || !out || max <= 0)
      return -1;
   int mod_arms = learning_attribution_compute_via_module(cells, n, out, max);
   if (mod_arms >= 0)
      return mod_arms;

   int arms = 0;
   for (int i = 0; i < n; i++)
   {
      const char *ab = cells[i].ablation;
      if (!ab[0] || strcmp(ab, LEARNING_ATTRIBUTION_BASELINE) == 0)
         continue; /* the baseline is what everything else is measured against */
      if (arm_index(out, arms, ab) >= 0 || arms >= max)
         continue;
      memset(&out[arms], 0, sizeof(out[arms]));
      snprintf(out[arms].ablation, sizeof(out[arms].ablation), "%s", ab);
      arms++;
   }

   /* Pair each arm's tasks against the baseline's. Sums stay in doubles
    * because a cell is a rate, not a count of passes. */
   for (int a = 0; a < arms; a++)
   {
      double base_sum = 0.0, arm_sum = 0.0;
      int paired = 0;
      for (int i = 0; i < n && paired < ATTRIBUTION_MAX_TASKS; i++)
      {
         if (strcmp(cells[i].ablation, out[a].ablation) != 0)
            continue;
         const learning_ablation_cell_t *base =
             find_cell(cells, n, cells[i].task_name, LEARNING_ATTRIBUTION_BASELINE);
         if (!base || base->total <= 0 || cells[i].total <= 0)
            continue; /* no counterfactual for this task: it cannot be paired */
         base_sum += cell_rate(base);
         arm_sum += cell_rate(&cells[i]);
         paired++;
      }

      out[a].tasks_compared = paired;
      out[a].baseline_passed = (int)(base_sum + 0.5);
      out[a].arm_passed = (int)(arm_sum + 0.5);
      if (paired >= LEARNING_ATTRIBUTION_MIN_TASKS)
      {
         out[a].delta = (base_sum - arm_sum) / (double)paired;
         out[a].attributable = 1;
      }
      else
      {
         /* Too thin to carry a claim. delta stays 0 so a caller that ignores
          * `attributable` reads "no measured effect" rather than a number
          * built from one or two runs. */
         out[a].delta = 0.0;
         out[a].attributable = 0;
      }
   }
   return arms;
}
