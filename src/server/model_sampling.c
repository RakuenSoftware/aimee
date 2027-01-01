/* model_sampling.c: curated opt-in sampling defaults for local delegates */
#include "model_sampling.h"
#include "util.h"
#include "model_provider.h"
#include "cJSON.h"
#include <ctype.h>
#include <string.h>

static const model_sampling_row_t g_sampling_rows[] = {
    {"ministral-3", 0.05, -1, -1, -1, -1,
     "https://huggingface.co/mistralai/Ministral-3-8B-Instruct-2512"},
    {"ministral", 0.05, -1, -1, -1, -1,
     "https://huggingface.co/mistralai/Ministral-3-8B-Instruct-2512"},
    {"qwen3", 0.6, 0.95, 20, 0.0, -1, "https://huggingface.co/Qwen/Qwen3-8B"},
    {"qwen_qwen3", 0.6, 0.95, 20, 0.0, -1, "https://huggingface.co/Qwen/Qwen3-8B"},
    {"gemma-4", 1.0, -1, 64, -1, -1, "https://huggingface.co/google/gemma-4-26b-it"},
    {"gemma4", 1.0, -1, 64, -1, -1, "https://huggingface.co/google/gemma-4-26b-it"},
    {"inkling-2-mini", 1.0, 1.0, 0, 0.0, -1,
     "https://huggingface.co/thinkingmachines/Inkling-2-Mini"},
    {"inkling2-mini", 1.0, 1.0, 0, 0.0, -1,
     "https://huggingface.co/thinkingmachines/Inkling-2-Mini"},
    {"deepseek-v4", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/deepseek-ai/DeepSeek-V4"},
    {"deepseek-v3.2", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/deepseek-ai/DeepSeek-V3.2"},
    {"deepseek-v3", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/deepseek-ai/DeepSeek-V3"},
    {"deepseek-r1", 0.6, 0.95, -1, -1, -1, "https://huggingface.co/deepseek-ai/DeepSeek-R1"},
    {"minimax-m4", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/MiniMaxAI/MiniMax-M4"},
    {"minimax-m3.1-flash", 1.0, 0.95, -1, -1, -1,
     "https://huggingface.co/MiniMaxAI/MiniMax-M3.1-Flash"},
    {"minimax-m3.1", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/MiniMaxAI/MiniMax-M3.1-Flash"},
    {"glm-5.4", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/zai-org/GLM-5.4"},
    {"glm-5.3-flash", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/zai-org/GLM-5.3-Flash"},
    {"glm-5.3", 1.0, 0.95, -1, -1, -1, "https://huggingface.co/zai-org/GLM-5.3-Flash"},
    {"granite", 0.0, -1, -1, -1, -1, "https://huggingface.co/ibm-granite"},
    {"mistral-small", 0.15, -1, -1, -1, -1,
     "https://huggingface.co/mistralai/Mistral-Small-3.2-24B-Instruct-2506"},
    {NULL, -1, -1, -1, -1, -1, NULL},
};

int model_sampling_get(const char *model_key, model_sampling_row_t *out)
{
   if (!model_key || !model_key[0])
      return 0;
   for (int i = 0; g_sampling_rows[i].model_key; i++)
   {
      if (str_contains_ci(model_key, g_sampling_rows[i].model_key))
      {
         if (out)
            *out = g_sampling_rows[i];
         return 1;
      }
   }
   return 0;
}

/* Models that accept exactly one temperature and 4xx on anything else.
 * |vendor| is the catalog vendor (agent_t.catalog_provider), which is derived
 * from the endpoint host, so this still applies to an agents.json entry that
 * names no wire provider at all — the case that made kimi-k3 fail every
 * delegate with "invalid temperature: only 1 is allowed for this model". */
static const struct
{
   const char *vendor;
   const char *model_key;
   double temperature;
} g_required_temperature[] = {
    {"moonshotai", "k3", 1.0},
    {"mistral", "mistral-vibe-cli", 1.0},
    {"mistral", "mistral-5", 1.0},
    {NULL, NULL, -1},
};

double model_sampling_required_temperature(const agent_t *agent)
{
   if (!agent || !agent->model[0])
      return -1;
   for (int i = 0; g_required_temperature[i].model_key; i++)
   {
      const char *vendor = g_required_temperature[i].vendor;
      if (vendor && strcmp(agent->catalog_provider, vendor) != 0 &&
          strcmp(agent->provider, vendor) != 0)
         continue;
      if (str_contains_ci(agent->model, g_required_temperature[i].model_key))
         return g_required_temperature[i].temperature;
   }
   return -1;
}

static double provider_fixed_temperature(const agent_t *agent)
{
   if (!agent || !agent->provider[0])
      return -1;
   model_provider_t *provider = model_provider_get(agent->provider);
   if (!provider || provider->fixed_temperature < 0)
      return -1;
   return (double)provider->fixed_temperature;
}

static int sampling_for_agent(const agent_t *agent, model_sampling_row_t *row)
{
   if (!agent || !agent->recommended_sampling)
      return 0;
   return model_sampling_get(agent->model, row);
}

model_sampling_row_t model_sampling_resolve(const agent_t *agent, double caller_temperature)
{
   model_sampling_row_t row = {
       .temperature = -1, .top_p = -1, .top_k = -1, .min_p = -1, .repeat_penalty = -1};
   (void)sampling_for_agent(agent, &row);
   double required = model_sampling_required_temperature(agent);
   if (required >= 0)
      row.temperature = required;
   else if (caller_temperature >= 0)
      row.temperature = caller_temperature;
   else if (row.temperature < 0)
      row.temperature = provider_fixed_temperature(agent);
   return row;
}
