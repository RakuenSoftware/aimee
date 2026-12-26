/* Native ABI adapter for the Go providers module's model registry. */
#include "model_registry.h"
#include "providers_client.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>

static const char *string(cJSON *o, const char *k)
{
   const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(o, k));
   return v ? v : "";
}
static double number(cJSON *o, const char *k)
{
   cJSON *v = cJSON_GetObjectItem(o, k);
   return cJSON_IsNumber(v) ? v->valuedouble : 0;
}
static cJSON *call(const char *op, const char *provider, const char *model, const char *name)
{
   cJSON *args = cJSON_CreateObject();
   if (provider)
      cJSON_AddStringToObject(args, "provider", provider);
   if (model)
      cJSON_AddStringToObject(args, "model", model);
   if (name)
      cJSON_AddStringToObject(args, "name", name);
   cJSON *reply = providers_module_request(op, args, "server", 0);
   cJSON_Delete(args);
   return reply;
}
int providers_decode_capability(cJSON *v, model_capability_t *out)
{
   if (!cJSON_IsObject(v) || !out)
      return 0;
   memset(out, 0, sizeof(*out));
#define S(field, key) snprintf(out->field, sizeof(out->field), "%s", string(v, key))
   S(provider, "provider");
   S(model_id, "model");
   S(display_name, "display_name");
   S(modalities, "modalities");
   S(knowledge_cutoff, "knowledge_cutoff");
#undef S
#define N(field, key) out->field = number(v, key)
   N(context_window, "context_window");
   N(max_output, "max_output");
   N(cost_in_per_mtok, "cost_in_per_mtok");
   N(cost_out_per_mtok, "cost_out_per_mtok");
   N(cost_cache_read_per_mtok, "cost_cache_read_per_mtok");
   N(flags, "flags_mask");
#undef N
   out->open_weights = cJSON_IsTrue(cJSON_GetObjectItem(v, "open_weights"));
   out->deprecated = cJSON_IsTrue(cJSON_GetObjectItem(v, "deprecated"));
   cJSON *bands = cJSON_GetObjectItem(v, "price_bands");
   int band_total = 0;
   int band_idx = 0;
   cJSON *b = NULL;
   cJSON_ArrayForEach(b, bands)
   {
      band_total++;
      if (band_idx < MODEL_PRICE_BANDS_MAX)
      {
         out->price_bands[band_idx].above_tokens = number(b, "above_tokens");
         out->price_bands[band_idx].in_per_mtok = number(b, "in_per_mtok");
         out->price_bands[band_idx].out_per_mtok = number(b, "out_per_mtok");
         out->price_bands[band_idx].cache_read_per_mtok = number(b, "cache_read_per_mtok");
         band_idx++;
      }
   }
   out->price_bands_truncated = band_total > MODEL_PRICE_BANDS_MAX;
   out->price_band_count = band_idx;
   return 1;
}
int model_capability_get(const char *provider, const char *id, model_capability_t *out)
{
   cJSON *r = call("metadata.show", provider, id, NULL);
   int ok = providers_decode_capability(cJSON_GetObjectItem(r, "model"), out);
   cJSON_Delete(r);
   return ok;
}
int model_context_window(const char *id)
{
   cJSON *r = call("metadata.context_window", NULL, id, NULL);
   int n = number(cJSON_GetObjectItem(r, "model"), "context_window");
   cJSON_Delete(r);
   return n;
}
int model_max_output(const char *provider, const char *id)
{
   cJSON *r = call("metadata.max_output", provider, id, NULL);
   model_capability_t cap;
   int ok = providers_decode_capability(cJSON_GetObjectItem(r, "model"), &cap);
   cJSON_Delete(r);
   return ok ? cap.max_output : 0;
}
int model_capability_resolve_ref(const char *ref, char *provider, size_t pn, char *id, size_t in,
                                 model_capability_t *out)
{
   cJSON *r = call("metadata.show", NULL, NULL, ref);
   model_capability_t cap;
   int ok = providers_decode_capability(cJSON_GetObjectItem(r, "model"), &cap);
   if (ok && ((provider && strlen(cap.provider) >= pn) || (id && strlen(cap.model_id) >= in)))
      ok = 0;
   if (ok)
   {
      if (provider && pn)
         snprintf(provider, pn, "%s", cap.provider);
      if (id && in)
         snprintf(id, in, "%s", cap.model_id);
      if (out)
         *out = cap;
   }
   cJSON_Delete(r);
   return ok;
}
int model_capability_list(model_capability_t *out, int max, unsigned required, int open)
{
   cJSON *a = cJSON_CreateObject();
   cJSON_AddNumberToObject(a, "limit", max);
   cJSON_AddNumberToObject(a, "required_flags", required);
   cJSON_AddBoolToObject(a, "open_weights_only", open);
   cJSON *r = providers_module_request("metadata.list", a, "server", 0);
   cJSON_Delete(a);
   int n = number(r, "count");
   cJSON *v = cJSON_GetObjectItem(r, "models");
   if (out && cJSON_IsArray(v))
   {
      int i = 0;
      cJSON *item = NULL;
      cJSON_ArrayForEach(item, v)
      {
         if (i >= max)
            break;
         providers_decode_capability(item, &out[i++]);
      }
   }
   cJSON_Delete(r);
   return n;
}
/* Enum/string conversion is part of the native ABI, with no catalog policy. */
void model_capability_format_flags(unsigned flags, char *buf, size_t n)
{
   static const char *names[] = {"reasoning", "tools",     "vision",           "pdf",
                                 "audio",     "streaming", "thinking_adaptive"};
   if (!buf || !n)
      return;
   buf[0] = 0;
   for (int i = 0; i < 7; i++)
      if (flags & (1u << i))
      {
         size_t len = strlen(buf);
         if (len < n)
            snprintf(buf + len, n - len, "%s%s", len ? "," : "", names[i]);
      }
}
