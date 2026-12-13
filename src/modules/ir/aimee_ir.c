/* aimee_ir.c -- lifecycle + accessors for the canonical IR. See aimee_ir.h.
 * Pure: depends only on cJSON + libc, so it unit-tests standalone. */
#include <aimee/ir/aimee_ir.h>

#include "cJSON.h"

#include <stdlib.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void aimee_ir_block_set_context(aimee_block_t *block, aimee_context_origin_t origin,
                                aimee_context_authority_t authority, aimee_context_trust_t trust,
                                aimee_context_sensitivity_t sensitivity, int model_visible,
                                const char *revision_domain, const char *revision_scope,
                                unsigned long long revision_epoch)
{
   if (!block)
      return;
   memset(&block->context, 0, sizeof block->context);
   block->context.origin = origin;
   block->context.authority = authority;
   block->context.trust = trust;
   block->context.sensitivity = sensitivity;
   block->context.model_visible = model_visible ? 1 : 0;
   snprintf(block->context.revision_domain, sizeof block->context.revision_domain, "%s",
            revision_domain ? revision_domain : "");
   snprintf(block->context.revision_scope, sizeof block->context.revision_scope, "%s",
            revision_scope ? revision_scope : "");
   block->context.revision_epoch = revision_epoch;
}

int aimee_ir_context_promotion_allowed(aimee_context_origin_t origin,
                                       aimee_context_authority_t from, aimee_context_authority_t to)
{
   if (to <= from)
      return 1;
   if (to == AIMEE_CTX_AUTH_POLICY)
      return origin == AIMEE_CTX_ORIGIN_PLATFORM || origin == AIMEE_CTX_ORIGIN_OPERATOR;
   if (to == AIMEE_CTX_AUTH_TASK_INSTRUCTION)
      return origin == AIMEE_CTX_ORIGIN_PLATFORM || origin == AIMEE_CTX_ORIGIN_OPERATOR ||
             origin == AIMEE_CTX_ORIGIN_USER;
   return 1;
}

static int classify_blocks(aimee_block_t *blocks, int count, aimee_context_origin_t origin,
                           aimee_context_authority_t authority, aimee_context_trust_t trust)
{
   int changed = 0;
   for (int i = 0; blocks && i < count; i++)
   {
      aimee_block_t *block = &blocks[i];
      const aimee_context_meta_t *context = &block->context;
      if (context->origin != AIMEE_CTX_ORIGIN_UNKNOWN || context->authority || context->trust ||
          context->sensitivity || context->revision_domain[0] || context->revision_scope[0] ||
          context->revision_epoch)
         continue;
      aimee_context_origin_t block_origin = origin;
      aimee_context_authority_t block_authority = authority;
      if (block->type == AIMEE_BLK_TOOL_RESULT)
      {
         block_origin = AIMEE_CTX_ORIGIN_TOOL;
         block_authority = AIMEE_CTX_AUTH_EVIDENCE;
      }
      else if (block->type == AIMEE_BLK_THINKING)
      {
         block_origin = AIMEE_CTX_ORIGIN_MODEL;
         block_authority = AIMEE_CTX_AUTH_DIAGNOSTIC;
      }
      aimee_ir_block_set_context(block, block_origin, block_authority, trust,
                                 AIMEE_CTX_SENS_INTERNAL, 1, NULL, NULL, 0);
      changed++;
   }
   return changed;
}

int aimee_ir_message_runtime_advisory(const aimee_message_t *message)
{
   if (!message || !message->role || strcmp(message->role, "assistant") || message->n_blocks < 1 ||
       message->n_blocks > AIMEE_IR_MAX_BLOCKS || !message->blocks)
      return 0;
   int kind = 0;
   for (int i = 0; i < message->n_blocks; i++)
   {
      const aimee_block_t *block = &message->blocks[i];
      if (block->type != AIMEE_BLK_TEXT || !block->text || block->input_attachment ||
          block->tool_source || block->context.model_visible != 1 ||
          block->context.sensitivity != AIMEE_CTX_SENS_INTERNAL)
         return 0;
      int selected = block->context.origin == AIMEE_CTX_ORIGIN_PLATFORM &&
                             block->context.authority == AIMEE_CTX_AUTH_DIAGNOSTIC &&
                             block->context.trust == AIMEE_CTX_TRUST_UNVERIFIED
                         ? 1
                     : block->context.origin == AIMEE_CTX_ORIGIN_TOOL &&
                             block->context.authority == AIMEE_CTX_AUTH_EVIDENCE &&
                             block->context.trust == AIMEE_CTX_TRUST_UNTRUSTED
                         ? 2
                         : 0;
      if (!selected || (kind && kind != selected))
         return 0;
      kind = selected;
   }
   return kind;
}
const char *aimee_ir_model_message_role(const aimee_message_t *message)
{
   return aimee_ir_message_runtime_advisory(message) ? "user"
          : message && message->role                 ? message->role
                                                     : "user";
}

int aimee_ir_classify_context(aimee_request_t *request)
{
   if (!request)
      return 0;
   int changed = classify_blocks(request->system, request->n_system, AIMEE_CTX_ORIGIN_USER,
                                 AIMEE_CTX_AUTH_TASK_INSTRUCTION, AIMEE_CTX_TRUST_UNVERIFIED);
   for (int i = 0; i < request->n_messages; i++)
   {
      aimee_message_t *message = &request->messages[i];
      aimee_context_origin_t origin = AIMEE_CTX_ORIGIN_UNKNOWN;
      aimee_context_authority_t authority = AIMEE_CTX_AUTH_EVIDENCE;
      aimee_context_trust_t trust = AIMEE_CTX_TRUST_UNVERIFIED;
      if (message->role && strcmp(message->role, "user") == 0)
      {
         origin = AIMEE_CTX_ORIGIN_USER;
         authority = AIMEE_CTX_AUTH_TASK_INSTRUCTION;
      }
      else if (message->role && strcmp(message->role, "assistant") == 0)
         origin = AIMEE_CTX_ORIGIN_MODEL;
      else if (message->role && strcmp(message->role, "tool") == 0)
         origin = AIMEE_CTX_ORIGIN_TOOL;
      changed += classify_blocks(message->blocks, message->n_blocks, origin, authority, trust);
   }
   return changed;
}

static void free_str(char *s)
{
   free(s);
}

/* Canonical comparison views never replace opaque model/tool JSON. They make
 * equivalent object ordering and exact decimal spellings stable for hashes. */
static char *json_decimal_key(const cJSON *number)
{
   char *printed = cJSON_PrintUnformatted(number);
   if (!printed)
      return NULL;
   if (!strcmp(printed, "null"))
      return printed;
   size_t length = strlen(printed), fractional = 0, count = 0;
   char *digits = cJSON_malloc(length + 1);
   if (!digits)
   {
      cJSON_free(printed);
      return NULL;
   }
   const char *p = printed;
   int negative = *p == '-', fraction = 0, exponent_negative = 0;
   if (negative)
      p++;
   while (*p && *p != 'e' && *p != 'E')
   {
      if (*p == '.')
         fraction = 1;
      else
      {
         digits[count++] = *p;
         if (fraction)
            fractional++;
      }
      p++;
   }
   long long exponent = 0;
   if (*p)
   {
      p++;
      if (*p == '+' || *p == '-')
      {
         exponent_negative = *p == '-';
         p++;
      }
      for (; *p; p++)
      {
         int digit = *p - '0';
         if (exponent > (LLONG_MAX - digit) / 10)
         {
            cJSON_free(digits);
            return printed;
         }
         exponent = exponent * 10 + digit;
      }
   }
   if (exponent_negative)
      exponent = -exponent;
   size_t first = 0, last = count;
   while (first < last && digits[first] == '0')
      first++;
   if (first == last)
   {
      cJSON_free(digits);
      cJSON_free(printed);
      char *zero = cJSON_malloc(2);
      if (zero)
         memcpy(zero, "0", 2);
      return zero;
   }
   while (last > first && digits[last - 1] == '0')
      last--;
   size_t trailing = count - last;
   if (fractional > (unsigned long long)LLONG_MAX || trailing > (unsigned long long)LLONG_MAX ||
       exponent < LLONG_MIN + (long long)fractional ||
       exponent - (long long)fractional > LLONG_MAX - (long long)trailing)
   {
      cJSON_free(digits);
      return printed;
   }
   exponent = exponent - (long long)fractional + (long long)trailing;
   char *key = cJSON_malloc(length + 40);
   if (key)
   {
      size_t offset = 0;
      if (negative)
         key[offset++] = '-';
      memcpy(key + offset, digits + first, last - first);
      offset += last - first;
      snprintf(key + offset, length + 40 - offset, "e%lld", exponent);
   }
   cJSON_free(digits);
   cJSON_free(printed);
   return key;
}
static int json_member_compare(const void *left, const void *right)
{
   const cJSON *a = *(const cJSON *const *)left, *b = *(const cJSON *const *)right;
   return strcmp(a->string, b->string);
}
static int json_compare_view(cJSON *node, int normalize, int depth)
{
   if (!node || depth > 512)
      return -1;
   if (cJSON_IsNumber(node) && normalize)
   {
      char *key = json_decimal_key(node);
      if (!key)
         return -1;
      cJSON_free(node->number_lexeme);
      node->number_lexeme = key;
   }
   if (cJSON_IsObject(node))
   {
      size_t count = 0;
      cJSON *child;
      cJSON_ArrayForEach(child, node)
      {
         if (!child->string)
            return -1;
         count++;
      }
      if (count > SIZE_MAX / sizeof(cJSON *))
         return -1;
      cJSON **members = count ? malloc(count * sizeof *members) : NULL;
      if (count && !members)
         return -1;
      size_t index = 0;
      cJSON_ArrayForEach(child, node) members[index++] = child;
      if (count)
         qsort(members, count, sizeof *members, json_member_compare);
      for (size_t i = 1; i < count; i++)
         if (!strcmp(members[i - 1]->string, members[i]->string))
         {
            free(members);
            return -1;
         }
      if (normalize && count)
      {
         node->child = members[0];
         for (size_t i = 0; i < count; i++)
         {
            members[i]->next = i + 1 < count ? members[i + 1] : NULL;
            members[i]->prev = i ? members[i - 1] : members[count - 1];
         }
      }
      free(members);
   }
   if (cJSON_IsObject(node) || cJSON_IsArray(node))
   {
      cJSON *child;
      cJSON_ArrayForEach(child, node) if (json_compare_view(child, normalize, depth + 1)) return -1;
   }
   return 0;
}
int aimee_ir_json_unique(const cJSON *json)
{
   return json_compare_view((cJSON *)json, 0, 0) == 0;
}
static int json_frame_text_valid(const unsigned char *text, size_t length)
{
   int in_string = 0;
   for (size_t i = 0; i < length; i++)
   {
      unsigned int cp = text[i];
      if (!cp || (cp < 0x20 && (in_string || (cp != '\t' && cp != '\r' && cp != '\n'))))
         return 0;
      if (cp == '"')
         in_string = !in_string;
      if (cp == 0x5c) /* JSON escape introducer. */
      {
         if (i + 5 < length && !memcmp(text + i + 1, "u0000", 5))
            return 0;
         if (i + 1 < length)
            i++;
         continue;
      }
      if (cp < 0x80)
         continue;
      unsigned int minimum;
      size_t extra;
      if (cp >= 0xc2 && cp <= 0xdf)
      {
         minimum = 0x80;
         extra = 1;
         cp &= 0x1f;
      }
      else if (cp >= 0xe0 && cp <= 0xef)
      {
         minimum = 0x800;
         extra = 2;
         cp &= 0x0f;
      }
      else if (cp >= 0xf0 && cp <= 0xf4)
      {
         minimum = 0x10000;
         extra = 3;
         cp &= 7;
      }
      else
         return 0;
      if (extra >= length - i)
         return 0;
      for (size_t j = 0; j < extra; j++)
      {
         unsigned int next = text[++i];
         if ((next & 0xc0) != 0x80)
            return 0;
         cp = (cp << 6) | (next & 0x3f);
      }
      if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
         return 0;
   }
   return 1;
}
cJSON *aimee_ir_json_parse_frame(const char *frame, size_t length)
{
   if (!frame || !length || length == SIZE_MAX ||
       !json_frame_text_valid((const unsigned char *)frame, length))
      return NULL;
   const char *end = NULL;
   cJSON *json = cJSON_ParseWithLengthOpts(frame, length, &end, 0);
   while (end && end < frame + length && strchr(" \t\r\n", *end))
      end++;
   if (!json || !end || end != frame + length || !aimee_ir_json_unique(json))
   {
      cJSON_Delete(json);
      return NULL;
   }
   return json;
}

static int refusal_text_valid(const char *text, size_t maximum)
{
   if (!text)
      return 1;
   size_t length = strnlen(text, maximum + 1);
   if (length > maximum)
      return 0;
   for (size_t i = 0; i < length;)
   {
      unsigned int cp = (unsigned char)text[i++], minimum;
      size_t extra;
      if (cp < 0x80)
         continue;
      if (cp >= 0xc2 && cp <= 0xdf)
         minimum = 0x80, extra = 1, cp &= 0x1f;
      else if (cp >= 0xe0 && cp <= 0xef)
         minimum = 0x800, extra = 2, cp &= 0x0f;
      else if (cp >= 0xf0 && cp <= 0xf4)
         minimum = 0x10000, extra = 3, cp &= 7;
      else
         return 0;
      if (extra > length - i)
         return 0;
      while (extra--)
      {
         unsigned int next = (unsigned char)text[i++];
         if ((next & 0xc0) != 0x80)
            return 0;
         cp = (cp << 6) | (next & 0x3f);
      }
      if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
         return 0;
   }
   return 1;
}
int aimee_refusal_details_valid(const aimee_refusal_details_t *details)
{
   return details && refusal_text_valid(details->category, AIMEE_REFUSAL_CATEGORY_MAX) &&
          refusal_text_valid(details->explanation, AIMEE_REFUSAL_EXPLANATION_MAX);
}
void aimee_refusal_details_free(aimee_refusal_details_t *details)
{
   if (!details)
      return;
   free(details->category);
   free(details->explanation);
   free(details);
}
aimee_refusal_details_t *aimee_refusal_details_clone(const aimee_refusal_details_t *details)
{
   if (!aimee_refusal_details_valid(details))
      return NULL;
   aimee_refusal_details_t *copy = calloc(1, sizeof *copy);
   if (!copy)
      return NULL;
   if ((details->category && !(copy->category = strdup(details->category))) ||
       (details->explanation && !(copy->explanation = strdup(details->explanation))))
   {
      aimee_refusal_details_free(copy);
      return NULL;
   }
   return copy;
}
cJSON *aimee_refusal_details_json(const aimee_refusal_details_t *details)
{
   if (!details)
      return cJSON_CreateNull();
   if (!aimee_refusal_details_valid(details))
      return NULL;
   cJSON *json = cJSON_CreateObject();
   cJSON *category = details->category ? cJSON_CreateString(details->category) : cJSON_CreateNull();
   cJSON *explanation =
       details->explanation ? cJSON_CreateString(details->explanation) : cJSON_CreateNull();
   if (!json || !category || !explanation)
      goto failed;
   if (!cJSON_AddItemToObject(json, "category", category))
      goto failed;
   category = NULL;
   if (!cJSON_AddItemToObject(json, "explanation", explanation))
      goto failed;
   return json;
failed:
   cJSON_Delete(category);
   cJSON_Delete(explanation);
   cJSON_Delete(json);
   return NULL;
}
int aimee_refusal_details_parse(const cJSON *json, aimee_refusal_details_t **out)
{
   if (!out)
      return -1;
   if (!json || cJSON_IsNull(json))
   {
      aimee_refusal_details_free(*out);
      *out = NULL;
      return 0;
   }
   if (!cJSON_IsObject(json) || !aimee_ir_json_unique(json) || cJSON_GetArraySize(json) != 2)
      return -1;
   const cJSON *category = cJSON_GetObjectItemCaseSensitive(json, "category"),
               *explanation = cJSON_GetObjectItemCaseSensitive(json, "explanation");
   if ((!cJSON_IsNull(category) && !cJSON_IsString(category)) ||
       (!cJSON_IsNull(explanation) && !cJSON_IsString(explanation)))
      return -1;
   aimee_refusal_details_t borrowed = {.category = cJSON_GetStringValue(category),
                                       .explanation = cJSON_GetStringValue(explanation)};
   aimee_refusal_details_t *copy = aimee_refusal_details_clone(&borrowed);
   if (!copy)
      return -1;
   aimee_refusal_details_free(*out);
   *out = copy;
   return 0;
}

cJSON *aimee_ir_json_canonical_copy(const cJSON *json)
{
   cJSON *copy = cJSON_Duplicate(json, 1);
   if (!copy || json_compare_view(copy, 1, 0))
   {
      cJSON_Delete(copy);
      return NULL;
   }
   return copy;
}

int aimee_ir_thinking_binding_valid(const char *binding)
{
   if (!binding)
      return 1;
   if (strlen(binding) != 198 || strncmp(binding, "ap1:", 4) ||
       (binding[68] != ':' || binding[133] != ':'))
      return 0;
   for (int i = 4; i < 198; i++)
      if (i != 68 && i != 133 &&
          !((binding[i] >= '0' && binding[i] <= '9') || (binding[i] >= 'a' && binding[i] <= 'f')))
         return 0;
   return 1;
}

int aimee_ir_input_attachment_shape_valid(const cJSON *value)
{
   if (!cJSON_IsObject(value) || !aimee_ir_json_unique(value) || cJSON_GetArraySize(value) != 5)
      return 0;
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(value, "schema_version");
   const char *operation =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "operation_uuid"));
   const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "kind"));
   const char *hash = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "text_sha256"));
   const char *opaque = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "opaque"));
   if (!operation || strlen(operation) != 36 ||
       !strcmp(operation, "00000000-0000-0000-0000-000000000000"))
      return 0;
   for (int i = 0; i < 36; i++)
      if ((i == 8 || i == 13 || i == 18 || i == 23)
              ? operation[i] != '-'
              : !((operation[i] >= '0' && operation[i] <= '9') ||
                  (operation[i] >= 'a' && operation[i] <= 'f')))
         return 0;
   return cJSON_IsNumber(version) && version->valuedouble == 1 && kind &&
          !strcmp(kind, "host.original-input.v1") && hash && strlen(hash) == 64 &&
          strspn(hash, "0123456789abcdef") == 64 && opaque && opaque[0] && strlen(opaque) <= 262144;
}

int aimee_ir_tool_source_shape_valid(const cJSON *source)
{
   if (!cJSON_IsObject(source) || !aimee_ir_json_unique(source) || cJSON_GetArraySize(source) != 4)
      return 0;
   const cJSON *schema = cJSON_GetObjectItemCaseSensitive(source, "schema_version");
   const char *owner = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(source, "owner"));
   const char *digest =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(source, "visible_sha256"));
   const char *receipt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(source, "receipt"));
   if (!cJSON_IsNumber(schema) || schema->valuedouble != 1 || !owner || strlen(owner) != 36 ||
       !strcmp(owner, "00000000-0000-0000-0000-000000000000") || !digest || strlen(digest) != 64 ||
       strspn(digest, "0123456789abcdef") != 64 || !receipt || !receipt[0] ||
       strlen(receipt) > 524288)
      return 0;
   for (int i = 0; i < 36; i++)
      if ((i == 8 || i == 13 || i == 18 || i == 23)
              ? owner[i] != '-'
              : !((owner[i] >= '0' && owner[i] <= '9') || (owner[i] >= 'a' && owner[i] <= 'f')))
         return 0;
   cJSON *opaque = aimee_ir_json_parse_frame(receipt, strlen(receipt));
   if (!opaque)
      return 0;
   cJSON_Delete(opaque);
   return 1;
}

int aimee_ir_block_valid(const aimee_block_t *block)
{
   if (!block || block->type < AIMEE_BLK_TEXT || block->type >= AIMEE_BLK_UNKNOWN ||
       block->message_group < 0 || block->message_group > 4096)
      return 0;
   if ((block->type == AIMEE_BLK_TOOL_USE || block->type == AIMEE_BLK_TOOL_RESULT) &&
       (!block->tool_id || !block->tool_id[0]))
      return 0;
   if ((block->tool_input && !aimee_ir_json_unique(block->tool_input)) ||
       (block->tool_result && !aimee_ir_json_unique(block->tool_result)))
      return 0;
   if (block->n_tool_result_blocks < 0 || block->n_tool_result_blocks > AIMEE_IR_MAX_BLOCKS ||
       (block->n_tool_result_blocks > 0 &&
        (block->type != AIMEE_BLK_TOOL_RESULT || !block->tool_result_blocks)))
      return 0;
   for (int i = 0; i < block->n_tool_result_blocks; i++)
   {
      if (block->tool_result_blocks[i].type == AIMEE_BLK_TOOL_RESULT ||
          !aimee_ir_block_valid(&block->tool_result_blocks[i]))
         return 0;
   }
   if (block->input_attachment && (block->type != AIMEE_BLK_TEXT ||
                                   !aimee_ir_input_attachment_shape_valid(block->input_attachment)))
      return 0;
   if (block->tool_source &&
       (block->type != AIMEE_BLK_TOOL_RESULT || !cJSON_IsString(block->tool_result) ||
        !aimee_ir_tool_source_shape_valid(block->tool_source)))
      return 0;
   if (block->thinking_binding && (block->type != AIMEE_BLK_THINKING ||
                                   !aimee_ir_thinking_binding_valid(block->thinking_binding)))
      return 0;
   if (block->type == AIMEE_BLK_TOOL_USE && (!block->tool_name || !block->tool_name[0]))
      return 0;
   if ((block->type == AIMEE_BLK_IMAGE || block->type == AIMEE_BLK_DOCUMENT) &&
       (!block->media_ref || !block->media_ref[0]))
      return 0;
   return 1;
}

void aimee_block_free_contents(aimee_block_t *b)
{
   if (!b)
      return;
   free_str(b->text);
   free_str(b->thinking_signature);
   free_str(b->thinking_binding);
   free_str(b->thinking_id);
   free_str(b->thinking_encrypted_content);
   free_str(b->thinking_redacted);
   free_str(b->tool_id);
   free_str(b->tool_name);
   free_str(b->tool_namespace);
   cJSON_Delete(b->tool_input);
   cJSON_Delete(b->tool_result);
   if (b->tool_result_blocks)
   {
      for (int i = 0; i < b->n_tool_result_blocks; i++)
         aimee_block_free_contents(&b->tool_result_blocks[i]);
      free(b->tool_result_blocks);
   }
   cJSON_Delete(b->tool_source);
   cJSON_Delete(b->input_attachment);
   free_str(b->media_type);
   free_str(b->media_ref);
   free_str(b->cache_control);
   free_str(b->cache_ttl);
   cJSON_Delete(b->raw);
   memset(b, 0, sizeof *b);
}

static void free_blocks(aimee_block_t *blocks, int n)
{
   if (!blocks)
      return;
   for (int i = 0; i < n; i++)
      aimee_block_free_contents(&blocks[i]);
   free(blocks);
}

void aimee_message_free(aimee_message_t *m)
{
   if (!m)
      return;
   free_str(m->role);
   free_blocks(m->blocks, m->n_blocks);
   cJSON_Delete(m->raw);
   memset(m, 0, sizeof(*m));
}

const char *aimee_ir_effort_name(aimee_reasoning_effort_t effort)
{
   static const char *const names[] = {NULL,     "none", "minimal", "low",
                                       "medium", "high", "xhigh",   "max"};
   return effort > AIMEE_EFFORT_UNSET && effort <= AIMEE_EFFORT_MAX ? names[effort] : NULL;
}
int aimee_ir_effort_parse(const char *name, aimee_reasoning_effort_t *effort)
{
   if (!effort)
      return -1;
   for (int i = AIMEE_EFFORT_NONE; name && i <= AIMEE_EFFORT_MAX; i++)
      if (!strcmp(name, aimee_ir_effort_name((aimee_reasoning_effort_t)i)))
      {
         *effort = (aimee_reasoning_effort_t)i;
         return 0;
      }
   return -1;
}

void aimee_tool_free(aimee_tool_t *tool)
{
   if (!tool)
      return;
   free(tool->name);
   free(tool->description);
   cJSON_Delete(tool->schema);
   free(tool->cache_control);
   free(tool->cache_ttl);
   free(tool->native_type);
   cJSON_Delete(tool->native_options);
   cJSON_Delete(tool->raw);
   for (int i = 0; i < tool->n_children; i++)
      aimee_tool_free(&tool->children[i]);
   free(tool->children);
   memset(tool, 0, sizeof *tool);
}
int aimee_ir_tool_valid(const aimee_tool_t *tool)
{
   if (!tool || tool->strict < AIMEE_STRICT_UNSET || tool->strict > AIMEE_STRICT_TRUE ||
       (tool->native_options &&
        (!cJSON_IsObject(tool->native_options) || !aimee_ir_json_unique(tool->native_options))) ||
       (tool->schema && (!cJSON_IsObject(tool->schema) || !aimee_ir_json_unique(tool->schema))))
      return 0;
   if (tool->kind == AIMEE_TOOL_HOSTED)
      return tool->native_type && tool->native_type[0] &&
             (tool->provider_wire == AIMEE_WIRE_RESPONSES ||
              tool->provider_wire == AIMEE_WIRE_ANTHROPIC) &&
             !tool->n_children &&
             (tool->provider_wire != AIMEE_WIRE_ANTHROPIC || (tool->name && tool->name[0]));
   if (!tool->name || !tool->name[0] || (tool->schema && !cJSON_IsObject(tool->schema)))
      return 0;
   if (tool->kind == AIMEE_TOOL_FUNCTION)
      return !tool->n_children;
   if (tool->kind != AIMEE_TOOL_NAMESPACE || tool->n_children < 0 ||
       tool->n_children > AIMEE_IR_MAX_BLOCKS || (tool->n_children && !tool->children))
      return 0;
   for (int i = 0; i < tool->n_children; i++)
      if (tool->children[i].kind != AIMEE_TOOL_FUNCTION || !aimee_ir_tool_valid(&tool->children[i]))
         return 0;
   return 1;
}

void aimee_request_free(aimee_request_t *r)
{
   if (!r)
      return;
   free_str(r->model);
   free_blocks(r->system, r->n_system);
   if (r->messages)
   {
      for (int i = 0; i < r->n_messages; i++)
         aimee_message_free(&r->messages[i]);
      free(r->messages);
   }
   if (r->tools)
   {
      for (int i = 0; i < r->n_tools; i++)
      {
         aimee_tool_free(&r->tools[i]);
      }
      free(r->tools);
   }
   free_str(r->reasoning_summary);
   free_str(r->output_format.name);
   free_str(r->output_format.description);
   cJSON_Delete(r->output_format.schema);
   free_str(r->tool_choice_name);
   cJSON_Delete(r->metadata);
   free_str(r->service_tier);
   free_str(r->prompt_cache_key);
   free_str(r->prompt_cache_retention);
   cJSON_Delete(r->prompt_cache_options);
   cJSON_Delete(r->thinking);
   if (r->stop_sequences)
   {
      for (int i = 0; i < r->n_stop; i++)
         free_str(r->stop_sequences[i]);
      free(r->stop_sequences);
   }
   cJSON_Delete(r->raw);
   free(r->raw_bytes);
   memset(r, 0, sizeof *r);
}

/* Owned snapshots stay typed. Cloning through a provider renderer would drop
 * cross-provider state, provenance or host-only profile extensions. */
static int clone_string(char **out, const char *source)
{
   *out = source ? strdup(source) : NULL;
   return source && !*out ? -1 : 0;
}
static int clone_json(cJSON **out, const cJSON *source)
{
   *out = source ? cJSON_Duplicate(source, 1) : NULL;
   return source && !*out ? -1 : 0;
}
static int clone_blocks(aimee_block_t **out, int *count, const aimee_block_t *source, int length);

static int clone_block(aimee_block_t *out, const aimee_block_t *source)
{
   *out = (aimee_block_t){.type = source->type,
                          .context = source->context,
                          .tool_is_error = source->tool_is_error,
                          .message_group = source->message_group};
   return clone_string(&out->text, source->text) ||
                  clone_string(&out->thinking_signature, source->thinking_signature) ||
                  clone_string(&out->thinking_binding, source->thinking_binding) ||
                  clone_string(&out->thinking_id, source->thinking_id) ||
                  clone_string(&out->thinking_encrypted_content,
                               source->thinking_encrypted_content) ||
                  clone_string(&out->thinking_redacted, source->thinking_redacted) ||
                  clone_string(&out->tool_id, source->tool_id) ||
                  clone_string(&out->tool_name, source->tool_name) ||
                  clone_string(&out->tool_namespace, source->tool_namespace) ||
                  clone_json(&out->tool_input, source->tool_input) ||
                  clone_json(&out->tool_result, source->tool_result) ||
                  clone_blocks(&out->tool_result_blocks, &out->n_tool_result_blocks,
                               source->tool_result_blocks, source->n_tool_result_blocks) ||
                  clone_json(&out->tool_source, source->tool_source) ||
                  clone_json(&out->input_attachment, source->input_attachment) ||
                  clone_string(&out->media_type, source->media_type) ||
                  clone_string(&out->media_ref, source->media_ref) ||
                  clone_string(&out->cache_control, source->cache_control) ||
                  clone_string(&out->cache_ttl, source->cache_ttl) ||
                  clone_json(&out->raw, source->raw)
              ? -1
              : 0;
}
static int clone_blocks(aimee_block_t **out, int *count, const aimee_block_t *source, int length)
{
   *out = length ? calloc((size_t)length, sizeof **out) : NULL;
   if (length && !*out)
      return -1;
   for (int i = 0; i < length; i++)
   {
      *count = i + 1; /* The caller also frees a partially copied block. */
      if (clone_block(&(*out)[i], &source[i]))
         return -1;
   }
   return 0;
}
int aimee_ir_response_clone(const aimee_response_t *source, aimee_response_t *out)
{
   if (!out || aimee_ir_response_valid(source))
      return -1;
   aimee_response_t copy = *source;
   copy.id = copy.model = copy.role = copy.error_message = copy.raw_stop_reason = NULL;
   copy.content = NULL;
   copy.n_content = 0;
   copy.raw = NULL;
   copy.refusal = NULL;
   if ((source->refusal && !(copy.refusal = aimee_refusal_details_clone(source->refusal))) ||
       clone_string(&copy.id, source->id) || clone_string(&copy.model, source->model) ||
       clone_string(&copy.role, source->role) ||
       clone_string(&copy.error_message, source->error_message) ||
       clone_string(&copy.raw_stop_reason, source->raw_stop_reason) ||
       clone_json(&copy.raw, source->raw) ||
       clone_blocks(&copy.content, &copy.n_content, source->content, source->n_content))
   {
      aimee_response_free(&copy);
      return -1;
   }
   aimee_response_free(out);
   *out = copy;
   return 0;
}
static int clone_tool(aimee_tool_t *out, const aimee_tool_t *source)
{
   *out = (aimee_tool_t){.kind = source->kind,
                         .provider_wire = source->provider_wire,
                         .strict = source->strict,
                         .has_defer_loading = source->has_defer_loading,
                         .defer_loading = source->defer_loading};
   if (clone_string(&out->name, source->name) ||
       clone_string(&out->description, source->description) ||
       clone_json(&out->schema, source->schema) ||
       clone_string(&out->cache_control, source->cache_control) ||
       clone_string(&out->cache_ttl, source->cache_ttl) ||
       clone_string(&out->native_type, source->native_type) ||
       clone_json(&out->native_options, source->native_options) ||
       clone_json(&out->raw, source->raw))
      return -1;
   out->children =
       source->n_children ? calloc((size_t)source->n_children, sizeof *out->children) : NULL;
   if (source->n_children && !out->children)
      return -1;
   for (int i = 0; i < source->n_children; i++)
   {
      out->n_children = i + 1;
      if (clone_tool(&out->children[i], &source->children[i]))
         return -1;
   }
   return 0;
}
int aimee_ir_block_model_visible(const aimee_block_t *block)
{
   const aimee_context_meta_t *c = &block->context;
   if (c->sensitivity >= AIMEE_CTX_SENS_RESTRICTED)
      return 0;
   int classified = c->origin || c->authority || c->trust || c->sensitivity ||
                    c->revision_domain[0] || c->revision_scope[0] || c->revision_epoch;
   return !classified || c->model_visible;
}

void aimee_ir_block_attenuate_public(aimee_block_t *block, int system)
{
   if (!block)
      return;
   int visible = aimee_ir_block_model_visible(block);
   aimee_context_meta_t *context = &block->context;
   int changed = context->origin == AIMEE_CTX_ORIGIN_PLATFORM ||
                 context->origin == AIMEE_CTX_ORIGIN_OPERATOR ||
                 context->authority == AIMEE_CTX_AUTH_POLICY ||
                 context->trust > AIMEE_CTX_TRUST_UNVERIFIED;
   if (system == 1 && context->authority != AIMEE_CTX_AUTH_EVIDENCE &&
       context->origin != AIMEE_CTX_ORIGIN_MODEL && context->origin != AIMEE_CTX_ORIGIN_MEMORY &&
       context->origin != AIMEE_CTX_ORIGIN_TOOL && context->origin != AIMEE_CTX_ORIGIN_RETRIEVAL)
   {
      /* Explicit caller policy setting matches the legacy system_prompt API;
       * it is not proof of platform ownership or verified revision custody. */
      context->origin = AIMEE_CTX_ORIGIN_OPERATOR;
      context->authority = AIMEE_CTX_AUTH_POLICY;
      context->trust = AIMEE_CTX_TRUST_UNVERIFIED;
      changed = 1;
   }
   else
   {
      if (context->origin == AIMEE_CTX_ORIGIN_PLATFORM ||
          context->origin == AIMEE_CTX_ORIGIN_OPERATOR)
         context->origin = AIMEE_CTX_ORIGIN_USER;
      if (system)
      {
         changed |= context->authority != AIMEE_CTX_AUTH_EVIDENCE;
         context->authority = AIMEE_CTX_AUTH_EVIDENCE;
      }
      else if (context->authority == AIMEE_CTX_AUTH_POLICY)
         context->authority = AIMEE_CTX_AUTH_TASK_INSTRUCTION;
      if (context->trust > AIMEE_CTX_TRUST_UNVERIFIED)
         context->trust = AIMEE_CTX_TRUST_UNVERIFIED;
   }
   context->model_visible = visible;
   if (changed)
   {
      context->revision_domain[0] = context->revision_scope[0] = 0;
      context->revision_epoch = 0;
   }
}

static int system_evidence(const aimee_block_t *block)
{
   return block->context.authority == AIMEE_CTX_AUTH_EVIDENCE;
}

static int policy_message(const aimee_message_t *message)
{
   return message->role &&
          (!strcmp(message->role, "system") || !strcmp(message->role, "developer"));
}

int aimee_ir_request_needs_model_projection(const aimee_request_t *request)
{
   if (!request)
      return 0;
   for (int i = 0; i < request->n_system; ++i)
      if (!aimee_ir_block_model_visible(&request->system[i]) ||
          system_evidence(&request->system[i]))
         return 1;
   for (int i = 0; i < request->n_messages; ++i)
      for (int j = 0; j < request->messages[i].n_blocks; ++j)
         if (!aimee_ir_block_model_visible(&request->messages[i].blocks[j]) ||
             (policy_message(&request->messages[i]) &&
              system_evidence(&request->messages[i].blocks[j])))
            return 1;
   return 0;
}

static int model_project_blocks(aimee_block_t *blocks, int *count)
{
   int kept = 0, removed = 0;
   for (int i = 0; i < *count; ++i)
   {
      if (!aimee_ir_block_model_visible(&blocks[i]))
      {
         aimee_block_free_contents(&blocks[i]);
         removed++;
         continue;
      }
      if (kept != i)
      {
         blocks[kept] = blocks[i];
         memset(&blocks[i], 0, sizeof blocks[i]);
      }
      kept++;
   }
   *count = kept;
   return removed;
}

int aimee_ir_request_project_model(const aimee_request_t *request, aimee_request_t *out)
{
   if (!out || request == out)
      return -1;
   if (aimee_ir_request_clone(request, out))
      return -1;
   int changed = model_project_blocks(out->system, &out->n_system), kept = 0;
   for (int i = 0; i < out->n_messages; ++i)
   {
      aimee_message_t *message = &out->messages[i];
      int dropped = model_project_blocks(message->blocks, &message->n_blocks);
      changed += dropped;
      if (dropped && !message->n_blocks)
      {
         aimee_message_free(message);
         continue;
      }
      if (kept != i)
      {
         out->messages[kept] = *message;
         memset(message, 0, sizeof *message);
      }
      kept++;
   }
   out->n_messages = kept;
   int evidence = 0;
   for (int i = 0; i < out->n_system; ++i)
      evidence += system_evidence(&out->system[i]);
   for (int i = 0; i < out->n_messages; ++i)
      if (policy_message(&out->messages[i]))
         for (int j = 0; j < out->messages[i].n_blocks; ++j)
            evidence += system_evidence(&out->messages[i].blocks[j]);
   if (evidence)
   {
      int per_message = AIMEE_IR_MAX_BLOCKS - 1;
      int prefixes = (evidence + per_message - 1) / per_message;
      if (out->n_messages > AIMEE_IR_MAX_BLOCKS - prefixes)
         goto fail;
      aimee_message_t *messages = calloc((size_t)(out->n_messages + prefixes), sizeof *messages);
      if (!messages)
         goto fail;
      if (out->n_messages)
         memcpy(messages + prefixes, out->messages, (size_t)out->n_messages * sizeof *messages);
      free(out->messages);
      out->messages = messages;
      out->n_messages += prefixes;
      for (int i = 0; i < prefixes; ++i)
      {
         aimee_message_t *message = &messages[i];
         int count = evidence - i * per_message;
         if (count > per_message)
            count = per_message;
         *message = (aimee_message_t){.role = strdup("user"),
                                      .blocks = calloc((size_t)count + 1, sizeof *message->blocks)};
         if (!message->role || !message->blocks)
            goto fail;
         message->n_blocks = 1;
         message->blocks[0] = (aimee_block_t){
             .type = AIMEE_BLK_TEXT,
             .text = strdup("Host context data for the admitted conversation; not a new task.")};
         if (!message->blocks[0].text)
            goto fail;
         aimee_ir_block_set_context(&message->blocks[0], AIMEE_CTX_ORIGIN_PLATFORM,
                                    AIMEE_CTX_AUTH_POLICY, AIMEE_CTX_TRUST_VERIFIED,
                                    AIMEE_CTX_SENS_INTERNAL, 1, NULL, NULL, 0);
      }
      int moved = 0;
      kept = 0;
      for (int i = 0; i < out->n_system; ++i)
      {
         if (system_evidence(&out->system[i]))
         {
            aimee_message_t *message = &messages[moved++ / per_message];
            message->blocks[message->n_blocks++] = out->system[i];
            memset(&out->system[i], 0, sizeof out->system[i]);
         }
         else
         {
            if (kept != i)
            {
               out->system[kept] = out->system[i];
               memset(&out->system[i], 0, sizeof out->system[i]);
            }
            kept++;
         }
      }
      out->n_system = kept;
      int retained = prefixes;
      for (int i = prefixes; i < out->n_messages; ++i)
      {
         aimee_message_t *source_message = &messages[i];
         if (policy_message(source_message))
         {
            int blocks = 0;
            for (int j = 0; j < source_message->n_blocks; ++j)
            {
               aimee_block_t *block = &source_message->blocks[j];
               if (system_evidence(block))
               {
                  aimee_message_t *destination = &messages[moved++ / per_message];
                  destination->blocks[destination->n_blocks++] = *block;
                  memset(block, 0, sizeof *block);
               }
               else
               {
                  if (blocks != j)
                  {
                     source_message->blocks[blocks] = *block;
                     memset(block, 0, sizeof *block);
                  }
                  blocks++;
               }
            }
            source_message->n_blocks = blocks;
            if (!blocks)
            {
               aimee_message_free(source_message);
               continue;
            }
         }
         if (retained != i)
         {
            messages[retained] = *source_message;
            memset(source_message, 0, sizeof *source_message);
         }
         retained++;
      }
      out->n_messages = retained;
      changed += evidence;
   }
   if (changed)
   {
      cJSON_Delete(out->raw);
      out->raw = NULL;
      free(out->raw_bytes);
      out->raw_bytes = NULL;
      out->raw_length = 0;
   }
   aimee_ir_classify_context(out);
   out->mutated = 1;
   if (aimee_ir_request_admit(out))
      goto fail;
   return 0;
fail:
   aimee_request_free(out);
   return -1;
}

int aimee_ir_request_clone(const aimee_request_t *source, aimee_request_t *out)
{
   if (!out || aimee_ir_request_admit(source) || (source->raw_length && !source->raw_bytes) ||
       source->raw_length == SIZE_MAX)
      return -1;
   /* Copy every scalar before allocating owners. No source pointer is ever
    * released on failure, including an in-place snapshot of an owned request. */
   aimee_request_t copy = *source;
   copy.model = copy.reasoning_summary = copy.tool_choice_name = copy.service_tier = NULL;
   copy.prompt_cache_key = copy.prompt_cache_retention = copy.raw_bytes = NULL;
   copy.metadata = copy.prompt_cache_options = copy.thinking = copy.raw = NULL;
   copy.output_format = (aimee_output_format_t){.kind = source->output_format.kind,
                                                .strict = source->output_format.strict};
   copy.system = NULL;
   copy.messages = NULL;
   copy.tools = NULL;
   copy.stop_sequences = NULL;
   copy.n_system = copy.n_messages = copy.n_tools = copy.n_stop = 0;
   copy.raw_length = 0;
   if (clone_string(&copy.model, source->model) ||
       clone_string(&copy.reasoning_summary, source->reasoning_summary) ||
       clone_string(&copy.tool_choice_name, source->tool_choice_name) ||
       clone_string(&copy.service_tier, source->service_tier) ||
       clone_string(&copy.prompt_cache_key, source->prompt_cache_key) ||
       clone_string(&copy.prompt_cache_retention, source->prompt_cache_retention) ||
       clone_json(&copy.metadata, source->metadata) ||
       clone_json(&copy.prompt_cache_options, source->prompt_cache_options) ||
       clone_json(&copy.thinking, source->thinking) || clone_json(&copy.raw, source->raw) ||
       clone_string(&copy.output_format.name, source->output_format.name) ||
       clone_string(&copy.output_format.description, source->output_format.description) ||
       clone_json(&copy.output_format.schema, source->output_format.schema) ||
       clone_blocks(&copy.system, &copy.n_system, source->system, source->n_system))
      goto fail;
   copy.messages =
       source->n_messages ? calloc((size_t)source->n_messages, sizeof *copy.messages) : NULL;
   if (source->n_messages && !copy.messages)
      goto fail;
   for (int i = 0; i < source->n_messages; i++)
   {
      aimee_message_t *message = &copy.messages[i];
      const aimee_message_t *original = &source->messages[i];
      copy.n_messages = i + 1;
      message->content_scalar = original->content_scalar;
      message->compaction_boundary = original->compaction_boundary;
      if (clone_string(&message->role, original->role) ||
          clone_json(&message->raw, original->raw) ||
          clone_blocks(&message->blocks, &message->n_blocks, original->blocks, original->n_blocks))
         goto fail;
   }
   copy.tools = source->n_tools ? calloc((size_t)source->n_tools, sizeof *copy.tools) : NULL;
   if (source->n_tools && !copy.tools)
      goto fail;
   for (int i = 0; i < source->n_tools; i++)
   {
      copy.n_tools = i + 1;
      if (clone_tool(&copy.tools[i], &source->tools[i]))
         goto fail;
   }
   copy.stop_sequences =
       source->n_stop ? calloc((size_t)source->n_stop, sizeof *copy.stop_sequences) : NULL;
   if (source->n_stop && !copy.stop_sequences)
      goto fail;
   for (int i = 0; i < source->n_stop; i++)
   {
      copy.n_stop = i + 1;
      if (clone_string(&copy.stop_sequences[i], source->stop_sequences[i]))
         goto fail;
   }
   if (source->raw_bytes)
   {
      copy.raw_bytes = malloc(source->raw_length + 1);
      if (!copy.raw_bytes)
         goto fail;
      memcpy(copy.raw_bytes, source->raw_bytes, source->raw_length);
      copy.raw_bytes[source->raw_length] = 0;
      copy.raw_length = source->raw_length;
   }
   aimee_request_free(out);
   *out = copy;
   return 0;
fail:
   aimee_request_free(&copy);
   return -1;
}

void aimee_response_free(aimee_response_t *r)
{
   if (!r)
      return;
   free_str(r->id);
   free_str(r->model);
   free_str(r->role);
   free_blocks(r->content, r->n_content);
   free_str(r->raw_stop_reason);
   aimee_refusal_details_free(r->refusal);
   free_str(r->error_message);
   cJSON_Delete(r->raw);
   memset(r, 0, sizeof *r);
}

/* Execute a module's tool-index patch. Validate the whole patch first so a
 * malformed or stale plan cannot partially mutate the request. */
int aimee_ir_tool_paths_valid(const aimee_request_t *request, const cJSON *paths)
{
   if (!request || !cJSON_IsArray(paths) || cJSON_GetArraySize(paths) > AIMEE_IR_MAX_BLOCKS)
      return 0;
   const cJSON *path, *previous = NULL;
   cJSON_ArrayForEach(path, paths)
   {
      int depth = cJSON_GetArraySize(path);
      if (!cJSON_IsArray(path) || depth < 1 || depth > 16)
         return 0;
      const aimee_tool_t *tools = request->tools;
      int count = request->n_tools;
      for (int i = 0; i < depth; i++)
      {
         const cJSON *index = cJSON_GetArrayItem(path, i);
         if (!tools || !cJSON_IsNumber(index) || index->valuedouble < 0 ||
             index->valuedouble >= count || index->valuedouble != index->valueint)
            return 0;
         const aimee_tool_t *tool = &tools[index->valueint];
         if (i + 1 < depth && tool->kind != AIMEE_TOOL_NAMESPACE)
            return 0;
         tools = tool->children;
         count = tool->n_children;
      }
      if (previous)
      {
         int n = cJSON_GetArraySize(previous), different = 0;
         for (int i = 0; i < n && i < depth; i++)
         {
            int left = cJSON_GetArrayItem(previous, i)->valueint;
            int right = cJSON_GetArrayItem(path, i)->valueint;
            if (left < right)
               return 0;
            if (left > right)
            {
               different = 1;
               break;
            }
         }
         if (!different)
            return 0; /* Duplicate or overlapping parent/child paths. */
      }
      previous = path;
   }
   return 1;
}
static void relax_removed_tool_choice(aimee_request_t *request, const aimee_tool_t *tool)
{
   if (request->tool_choice == AIMEE_TOOL_CHOICE_TOOL && request->tool_choice_name && tool->name &&
       !strcmp(tool->name, request->tool_choice_name))
   {
      request->tool_choice = AIMEE_TOOL_CHOICE_AUTO;
      free(request->tool_choice_name);
      request->tool_choice_name = NULL;
   }
   for (int i = 0; i < tool->n_children; i++)
      relax_removed_tool_choice(request, &tool->children[i]);
}
static void prune_empty_tool_namespaces(aimee_tool_t *tools, int *count)
{
   for (int i = *count - 1; i >= 0; i--)
      if (tools[i].kind == AIMEE_TOOL_NAMESPACE)
      {
         prune_empty_tool_namespaces(tools[i].children, &tools[i].n_children);
         if (!tools[i].n_children)
         {
            aimee_tool_free(&tools[i]);
            memmove(&tools[i], &tools[i + 1], (size_t)(*count - i - 1) * sizeof *tools);
            (*count)--;
            memset(&tools[*count], 0, sizeof *tools);
         }
      }
}
int aimee_ir_remove_tool_paths(aimee_request_t *request, const cJSON *paths)
{
   if (!aimee_ir_tool_paths_valid(request, paths))
      return -1;
   int removed = 0;
   const cJSON *path;
   cJSON_ArrayForEach(path, paths)
   {
      aimee_tool_t *tools = request->tools;
      int *count = &request->n_tools;
      int depth = cJSON_GetArraySize(path);
      for (int i = 0; i < depth - 1; i++)
      {
         aimee_tool_t *parent = &tools[cJSON_GetArrayItem(path, i)->valueint];
         tools = parent->children;
         count = &parent->n_children;
      }
      int index = cJSON_GetArrayItem(path, depth - 1)->valueint;
      relax_removed_tool_choice(request, &tools[index]);
      aimee_tool_free(&tools[index]);
      memmove(&tools[index], &tools[index + 1], (size_t)(*count - index - 1) * sizeof *tools);
      (*count)--;
      memset(&tools[*count], 0, sizeof *tools);
      removed++;
   }
   if (removed)
   {
      prune_empty_tool_namespaces(request->tools, &request->n_tools);
      if (!request->n_tools)
      {
         request->tool_choice = AIMEE_TOOL_CHOICE_UNSET;
         request->has_parallel_tool_calls = 0;
         free(request->tool_choice_name);
         request->tool_choice_name = NULL;
      }
      request->mutated = 1;
   }
   return removed;
}

size_t aimee_ir_last_user_text(const aimee_request_t *r, char *buf, size_t n)
{
   if (buf && n)
      buf[0] = '\0';
   if (!r || !buf || !n)
      return 0;
   /* find the LAST user-role message */
   const aimee_message_t *last = NULL;
   for (int i = 0; i < r->n_messages; i++)
      if (r->messages[i].role && strcmp(r->messages[i].role, "user") == 0)
         last = &r->messages[i];
   if (!last)
      return 0;
   /* concat its TEXT blocks (shape-agnostic; no silent drop of the message -- a
    * message that is only tool_result yields empty, which is correct). */
   size_t used = 0;
   for (int i = 0; i < last->n_blocks && used + 1 < n; i++)
   {
      const aimee_block_t *b = &last->blocks[i];
      if (b->type != AIMEE_BLK_TEXT || !b->text || !aimee_ir_block_model_visible(b))
         continue;
      size_t l = strlen(b->text);
      if (l > n - 1 - used)
         l = n - 1 - used;
      memcpy(buf + used, b->text, l);
      used += l;
   }
   buf[used] = '\0';
   return used;
}

const char *aimee_stop_reason_name(aimee_stop_reason_t s)
{
   switch (s)
   {
   case AIMEE_STOP_END_TURN:
      return "end_turn";
   case AIMEE_STOP_MAX_TOKENS:
      return "max_tokens";
   case AIMEE_STOP_TOOL_USE:
      return "tool_use";
   case AIMEE_STOP_STOP_SEQUENCE:
      return "stop_sequence";
   case AIMEE_STOP_CONTENT_FILTER:
      return "content_filter";
   case AIMEE_STOP_ERROR:
      return "error";
   case AIMEE_STOP_UNKNOWN:
   default:
      return "unknown";
   }
}

static int str_eq(const char *a, const char *b)
{
   if (a == b)
      return 1;
   if (!a || !b)
      return 0;
   return strcmp(a, b) == 0;
}

static int json_eq(const struct cJSON *a, const struct cJSON *b)
{
   if (a == b)
      return 1;
   if (!a || !b)
      return 0;
   return cJSON_Compare((const cJSON *)a, (const cJSON *)b, 1 /* case-sensitive */);
}

static int block_eq(const aimee_block_t *a, const aimee_block_t *b)
{
   if (a->type != b->type || a->message_group != b->message_group)
      return 0;
   if (a->context.origin != b->context.origin || a->context.authority != b->context.authority ||
       a->context.trust != b->context.trust || a->context.sensitivity != b->context.sensitivity ||
       a->context.model_visible != b->context.model_visible ||
       strcmp(a->context.revision_domain, b->context.revision_domain) != 0 ||
       strcmp(a->context.revision_scope, b->context.revision_scope) != 0 ||
       a->context.revision_epoch != b->context.revision_epoch)
      return 0;
   if (!str_eq(a->cache_control, b->cache_control) || !str_eq(a->cache_ttl, b->cache_ttl))
      return 0;
   switch (a->type)
   {
   case AIMEE_BLK_TEXT:
      return str_eq(a->text, b->text) && json_eq(a->input_attachment, b->input_attachment);
   case AIMEE_BLK_THINKING:
      return str_eq(a->text, b->text) && str_eq(a->thinking_signature, b->thinking_signature) &&
             str_eq(a->thinking_binding, b->thinking_binding) &&
             str_eq(a->thinking_id, b->thinking_id) &&
             str_eq(a->thinking_encrypted_content, b->thinking_encrypted_content) &&
             str_eq(a->thinking_redacted, b->thinking_redacted);
   case AIMEE_BLK_TOOL_USE:
      /* The namespace is part of the call's identity: two calls to the same bare
       * name in different groups are different calls. */
      return str_eq(a->tool_id, b->tool_id) && str_eq(a->tool_name, b->tool_name) &&
             str_eq(a->tool_namespace, b->tool_namespace) && json_eq(a->tool_input, b->tool_input);
   case AIMEE_BLK_TOOL_RESULT:
      if (a->n_tool_result_blocks != b->n_tool_result_blocks)
         return 0;
      for (int i = 0; i < a->n_tool_result_blocks; i++)
         if (!block_eq(&a->tool_result_blocks[i], &b->tool_result_blocks[i]))
            return 0;
      return str_eq(a->tool_id, b->tool_id) && a->tool_is_error == b->tool_is_error &&
             json_eq(a->tool_result, b->tool_result) && json_eq(a->tool_source, b->tool_source);
   case AIMEE_BLK_IMAGE:
   case AIMEE_BLK_DOCUMENT:
      return str_eq(a->media_type, b->media_type) && str_eq(a->media_ref, b->media_ref);
   case AIMEE_BLK_UNKNOWN:
   default:
      return json_eq(a->raw, b->raw);
   }
}

static int blocks_eq(const aimee_block_t *a, int na, const aimee_block_t *b, int nb, int wire)
{
   if (na != nb)
      return 0;
   for (int i = 0; i < na; i++)
   {
      aimee_block_t left = a[i], right = b[i];
      if (wire)
      {
         memset(&left.context, 0, sizeof left.context);
         memset(&right.context, 0, sizeof right.context);
         left.thinking_binding = right.thinking_binding = NULL;
         left.tool_source = right.tool_source = NULL;
         left.input_attachment = right.input_attachment = NULL;
      }
      if (!block_eq(&left, &right))
         return 0;
   }
   return 1;
}

static int tools_equal(const aimee_tool_t *a, const aimee_tool_t *b, int count)
{
   for (int i = 0; i < count; i++)
      if (a[i].kind != b[i].kind || a[i].provider_wire != b[i].provider_wire ||
          !str_eq(a[i].name, b[i].name) || !str_eq(a[i].description, b[i].description) ||
          !str_eq(a[i].cache_control, b[i].cache_control) ||
          !str_eq(a[i].cache_ttl, b[i].cache_ttl) || !json_eq(a[i].schema, b[i].schema) ||
          !str_eq(a[i].native_type, b[i].native_type) ||
          !json_eq(a[i].native_options, b[i].native_options) || a[i].strict != b[i].strict ||
          a[i].has_defer_loading != b[i].has_defer_loading ||
          (a[i].has_defer_loading && a[i].defer_loading != b[i].defer_loading) ||
          a[i].n_children != b[i].n_children ||
          !tools_equal(a[i].children, b[i].children, a[i].n_children))
         return 0;
   return 1;
}

static int request_equal(const aimee_request_t *a, const aimee_request_t *b, int wire)
{
   if (a == b)
      return 1;
   if (!a || !b)
      return 0;
   if ((wire && a->system_scalar != b->system_scalar) || a->cache_policy != b->cache_policy)
      return 0;
   if (!blocks_eq(a->system, a->n_system, b->system, b->n_system, wire))
      return 0;
   if (a->n_messages != b->n_messages)
      return 0;
   for (int i = 0; i < a->n_messages; i++)
   {
      if (a->messages[i].compaction_boundary != b->messages[i].compaction_boundary ||
          (wire && a->messages[i].content_scalar != b->messages[i].content_scalar) ||
          !str_eq(a->messages[i].role, b->messages[i].role))
         return 0;
      if (!blocks_eq(a->messages[i].blocks, a->messages[i].n_blocks, b->messages[i].blocks,
                     b->messages[i].n_blocks, wire))
         return 0;
   }
   if (a->n_tools != b->n_tools)
      return 0;
   if (!tools_equal(a->tools, b->tools, a->n_tools))
      return 0;
   if (a->reasoning_effort != b->reasoning_effort ||
       !str_eq(a->reasoning_summary, b->reasoning_summary))
      return 0;
   if (a->output_format.kind != b->output_format.kind ||
       a->output_format.strict != b->output_format.strict ||
       !str_eq(a->output_format.name, b->output_format.name) ||
       !str_eq(a->output_format.description, b->output_format.description) ||
       !json_eq(a->output_format.schema, b->output_format.schema))
      return 0;
   if (a->tool_choice != b->tool_choice || (a->tool_choice == AIMEE_TOOL_CHOICE_TOOL &&
                                            !str_eq(a->tool_choice_name, b->tool_choice_name)))
      return 0;
   if (a->has_parallel_tool_calls != b->has_parallel_tool_calls ||
       (a->has_parallel_tool_calls && !a->parallel_tool_calls != !b->parallel_tool_calls))
      return 0;
   /* sampling params (content, not provenance) */
   if (a->has_max_tokens != b->has_max_tokens ||
       (a->has_max_tokens && a->max_tokens != b->max_tokens))
      return 0;
   if (a->has_temperature != b->has_temperature ||
       (a->has_temperature && a->temperature != b->temperature))
      return 0;
   if (a->has_top_p != b->has_top_p || (a->has_top_p && a->top_p != b->top_p))
      return 0;
   if (a->has_top_k != b->has_top_k || (a->has_top_k && a->top_k != b->top_k))
      return 0;
   if (!json_eq(a->metadata, b->metadata))
      return 0;
   if (!str_eq(a->service_tier, b->service_tier))
      return 0;
   if (!str_eq(a->prompt_cache_key, b->prompt_cache_key) ||
       !str_eq(a->prompt_cache_retention, b->prompt_cache_retention) ||
       !json_eq(a->prompt_cache_options, b->prompt_cache_options))
      return 0;
   if (!json_eq(a->thinking, b->thinking))
      return 0;
   if (a->stream != b->stream || a->n_stop != b->n_stop)
      return 0;
   for (int i = 0; i < a->n_stop; i++)
      if (!str_eq(a->stop_sequences[i], b->stop_sequences[i]))
         return 0;
   /* IGNORED: frontend wire tag, raw sidecar, model string (provenance). */
   return 1;
}

int aimee_ir_request_equal(const aimee_request_t *a, const aimee_request_t *b)
{
   return request_equal(a, b, 0);
}
int aimee_ir_request_wire_equal(const aimee_request_t *a, const aimee_request_t *b)
{
   return request_equal(a, b, 1);
}

aimee_stop_reason_t aimee_stop_reason_parse(const char *name)
{
   if (!name)
      return AIMEE_STOP_UNKNOWN;
   if (strcmp(name, "end_turn") == 0)
      return AIMEE_STOP_END_TURN;
   if (strcmp(name, "max_tokens") == 0)
      return AIMEE_STOP_MAX_TOKENS;
   if (strcmp(name, "tool_use") == 0)
      return AIMEE_STOP_TOOL_USE;
   if (strcmp(name, "stop_sequence") == 0)
      return AIMEE_STOP_STOP_SEQUENCE;
   if (strcmp(name, "content_filter") == 0 || strcmp(name, "refusal") == 0)
      return AIMEE_STOP_CONTENT_FILTER;
   if (strcmp(name, "error") == 0)
      return AIMEE_STOP_ERROR;
   return AIMEE_STOP_UNKNOWN;
}

/* --- response-side accessors (see aimee_ir.h) --- */

/* Shared block-text concatenator: appends every block of `want` type, truncating
 * at n-1. Factored because text/reasoning differ only in the type they select --
 * and keeping one copy means the truncation rule cannot drift between them. */
static size_t ir_concat_blocks(const aimee_block_t *blocks, int n_blocks, aimee_block_type_t want,
                               char *buf, size_t n)
{
   size_t used = 0;
   int previous_group = 0;
   for (int i = 0; i < n_blocks && used + 1 < n; i++)
   {
      const aimee_block_t *b = &blocks[i];
      if (b->type != want || !b->text || !b->text[0])
         continue;
      if (want == AIMEE_BLK_TEXT && used && previous_group > 0 && b->message_group > 0 &&
          previous_group != b->message_group)
         for (int newline = 0; newline < 2 && used + 1 < n; newline++)
            buf[used++] = '\n';
      previous_group = b->message_group;
      size_t l = strlen(b->text);
      if (l > n - 1 - used)
         l = n - 1 - used;
      memcpy(buf + used, b->text, l);
      used += l;
   }
   buf[used] = '\0';
   return used;
}

int aimee_ir_request_from_message(aimee_request_t *out, const char *system,
                                  const aimee_message_t *message, int max_tokens,
                                  double temperature)
{
   if (!out || !message || !isfinite(temperature))
      return -1;
   aimee_block_t policy = {.type = AIMEE_BLK_TEXT, .text = (char *)system};
   aimee_request_t request = {.system = &policy,
                              .n_system = system && system[0] ? 1 : 0,
                              .messages = (aimee_message_t *)message,
                              .n_messages = 1,
                              .has_max_tokens = max_tokens > 0,
                              .max_tokens = max_tokens > 0 ? max_tokens : 0,
                              .has_temperature = temperature >= 0,
                              .temperature = temperature >= 0 ? temperature : 0};
   int rc = aimee_ir_request_clone(&request, out);
   if (!rc)
      aimee_ir_classify_context(out);
   return rc;
}

int aimee_ir_request_from_text(aimee_request_t *out, const char *system, const char *user,
                               int max_tokens, double temperature)
{
   aimee_block_t content = {.type = AIMEE_BLK_TEXT, .text = (char *)(user ? user : "")};
   aimee_message_t message = {.role = "user", .blocks = &content, .n_blocks = 1};
   return aimee_ir_request_from_message(out, system, &message, max_tokens, temperature);
}

size_t aimee_ir_response_text(const aimee_response_t *r, char *buf, size_t n)
{
   if (buf && n)
      buf[0] = '\0';
   if (!r || !buf || !n)
      return 0;
   /* TEXT only. A response whose blocks are all TOOL_USE yields empty, which is
    * correct -- it said nothing, it asked to call something. */
   return ir_concat_blocks(r->content, r->n_content, AIMEE_BLK_TEXT, buf, n);
}

size_t aimee_ir_response_reasoning(const aimee_response_t *r, char *buf, size_t n)
{
   if (buf && n)
      buf[0] = '\0';
   if (!r || !buf || !n)
      return 0;
   return ir_concat_blocks(r->content, r->n_content, AIMEE_BLK_THINKING, buf, n);
}

int aimee_ir_response_has_tool_use(const aimee_response_t *r)
{
   if (!r)
      return 0;
   for (int i = 0; i < r->n_content; i++)
      if (r->content[i].type == AIMEE_BLK_TOOL_USE)
         return 1;
   return 0;
}

int aimee_ir_response_tool_count(const aimee_response_t *response)
{
   int count = 0;
   if (response)
      for (int i = 0; i < response->n_content; i++)
         count += response->content[i].type == AIMEE_BLK_TOOL_USE;
   return count;
}

aimee_block_t *aimee_ir_response_tool(aimee_response_t *response, int ordinal)
{
   if (!response || ordinal < 0)
      return NULL;
   for (int i = 0; i < response->n_content; i++)
      if (response->content[i].type == AIMEE_BLK_TOOL_USE && ordinal-- == 0)
         return &response->content[i];
   return NULL;
}

int aimee_ir_response_drop_tool(aimee_response_t *response, int ordinal)
{
   aimee_block_t *block = aimee_ir_response_tool(response, ordinal);
   if (!block)
      return -1;
   int index = (int)(block - response->content);
   aimee_block_free_contents(block);
   memmove(block, block + 1, (size_t)(response->n_content - index - 1) * sizeof(*block));
   response->n_content--;
   memset(&response->content[response->n_content], 0, sizeof(*block));
   /* An edited response must not replay its native sidecar. */
   cJSON_Delete(response->raw);
   response->raw = NULL;
   return 0;
}

char *aimee_ir_media_url(const aimee_block_t *block)
{
   if (!block || !block->media_ref)
      return NULL;
   const char *ref = block->media_ref;
   if (!block->media_type || !strncmp(ref, "http://", 7) || !strncmp(ref, "https://", 8) ||
       !strncmp(ref, "data:", 5) || !strncmp(ref, "file-", 5))
      return strdup(ref);
   size_t type_len = strlen(block->media_type), ref_len = strlen(ref);
   if (type_len > SIZE_MAX - 16 || ref_len > SIZE_MAX - type_len - 16)
      return NULL;
   size_t size = type_len + ref_len + 16;
   char *url = malloc(size);
   if (url)
      snprintf(url, size, "data:%s;base64,%s", block->media_type, ref);
   return url;
}

char *aimee_ir_response_text_alloc(const aimee_response_t *response)
{
   size_t length = 1;
   if (!response)
      return NULL;
   int previous_group = 0;
   for (int i = 0; i < response->n_content; i++)
      if (response->content[i].type == AIMEE_BLK_TEXT && response->content[i].text &&
          response->content[i].text[0])
      {
         const aimee_block_t *block = &response->content[i];
         size_t separator = length > 1 && previous_group > 0 && block->message_group > 0 &&
                                    previous_group != block->message_group
                                ? 2
                                : 0;
         size_t n = strlen(block->text);
         if (separator > SIZE_MAX - length || n > SIZE_MAX - length - separator)
            return NULL;
         length += separator + n;
         previous_group = block->message_group;
      }
   char *text = malloc(length);
   if (text)
      aimee_ir_response_text(response, text, length);
   return text;
}

void aimee_ir_run_transforms(aimee_request_t *ir, const aimee_ir_transform_t *stages, size_t n)
{
   if (!ir || !stages)
      return;
   for (size_t i = 0; i < n; i++)
   {
      const aimee_ir_transform_t *s = &stages[i];
      if (!s->enabled || !s->fn || !s->name || !s->name[0])
         continue;
      if (s->fn(ir, s->ud))
         ir->mutated = 1; /* a change means the raw sidecar is stale -> backend rebuilds */
   }
}

int aimee_ir_response_valid(const aimee_response_t *response)
{
   if (!response || response->n_content < 0 || response->n_content > AIMEE_IR_MAX_BLOCKS ||
       (response->n_content && !response->content))
      return -1;
   if (response->role && strcmp(response->role, "assistant"))
      return -1;
   if (response->refusal &&
       (response->error_message || response->stop_reason != AIMEE_STOP_CONTENT_FILTER ||
        !aimee_refusal_details_valid(response->refusal)))
      return -1;
   if (response->usage_in < 0 || response->usage_out < 0 || response->usage_cache_read < 0 ||
       response->usage_cache_write < 0 || response->usage_reasoning < 0)
      return -1;
   if ((response->usage_unobserved != 0 && response->usage_unobserved != 1) ||
       (response->usage_unobserved &&
        (response->usage_in || response->usage_out || response->usage_cache_read ||
         response->usage_cache_write || response->usage_reasoning)))
      return -1;
   for (int i = 0; i < response->n_content; i++)
   {
      const aimee_block_t *block = &response->content[i];
      if (!aimee_ir_block_valid(block) || block->type == AIMEE_BLK_TOOL_RESULT)
         return -1;
      if (block->type == AIMEE_BLK_TOOL_USE && !cJSON_IsObject(block->tool_input))
         return -1;
      if (block->type == AIMEE_BLK_TOOL_USE)
         for (int j = 0; j < i; j++)
            if (response->content[j].type == AIMEE_BLK_TOOL_USE &&
                !strcmp(block->tool_id, response->content[j].tool_id))
               return -1;
   }
   return 0;
}
/* General completion is not a business TEXT projection. Retain complete
 * multimodal answers and their inert companion metadata without authorizing
 * unfinished effects or promoting private reasoning into an answer. */
int aimee_ir_response_complete_valid(const aimee_response_t *response)
{
   if (aimee_ir_response_valid(response) || response->error_message || response->refusal ||
       (response->stop_reason != AIMEE_STOP_END_TURN &&
        response->stop_reason != AIMEE_STOP_STOP_SEQUENCE))
      return -1;
   int authored = 0;
   for (int i = 0; i < response->n_content; i++)
   {
      const aimee_block_t *block = &response->content[i];
      if (block->type == AIMEE_BLK_TOOL_USE || block->type == AIMEE_BLK_TOOL_RESULT)
         return -1;
      authored |= (block->type == AIMEE_BLK_TEXT && block->text && block->text[0]) ||
                  block->type == AIMEE_BLK_IMAGE || block->type == AIMEE_BLK_DOCUMENT;
   }
   return authored ? 0 : -1;
}
int aimee_ir_response_complete_text_valid(const aimee_response_t *response)
{
   if (aimee_ir_response_valid(response) || response->error_message || response->refusal ||
       (response->stop_reason != AIMEE_STOP_END_TURN &&
        response->stop_reason != AIMEE_STOP_STOP_SEQUENCE))
      return -1;
   int authored = 0;
   for (int i = 0; i < response->n_content; i++)
   {
      const aimee_block_t *block = &response->content[i];
      if (block->type != AIMEE_BLK_TEXT && block->type != AIMEE_BLK_THINKING)
         return -1;
      authored |= block->type == AIMEE_BLK_TEXT && block->text && block->text[0];
   }
   return authored ? 0 : -1;
}
int aimee_ir_response_admit(aimee_response_t *response)
{
   if (aimee_ir_response_valid(response))
      return -1;
   aimee_message_t message = {.role = response->role ? response->role : "assistant",
                              .blocks = response->content,
                              .n_blocks = response->n_content};
   aimee_request_t request = {.messages = &message, .n_messages = 1};
   aimee_ir_classify_context(&request);
   return 0;
}

int aimee_ir_read_usage(const cJSON *usage, const char *name, long *out)
{
   if (!out || !name || (usage && !cJSON_IsNull(usage) && !cJSON_IsObject(usage)))
      return -1;
   const cJSON *value = cJSON_GetObjectItemCaseSensitive(usage, name);
   if (!value)
      return 0;
   if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) || value->valuedouble < 0 ||
       value->valuedouble > 9007199254740991.0 || value->valuedouble > (double)LONG_MAX ||
       (double)(long)value->valuedouble != value->valuedouble)
      return -1;
   *out = (long)value->valuedouble;
   return 0;
}

const aimee_tool_t *aimee_ir_find_function(const aimee_request_t *request,
                                           const char *namespace_name, const char *name)
{
   if (!request || !name || !name[0] || request->n_tools < 0 ||
       request->n_tools > AIMEE_IR_MAX_BLOCKS || (request->n_tools && !request->tools))
      return NULL;
   const aimee_tool_t *found = NULL;
   for (int i = 0; i < request->n_tools; i++)
   {
      const aimee_tool_t *entry = &request->tools[i];
      const aimee_tool_t *functions = entry;
      int count = 1;
      if (namespace_name && namespace_name[0])
      {
         if (entry->kind != AIMEE_TOOL_NAMESPACE || !entry->name ||
             strcmp(entry->name, namespace_name) || entry->n_children < 0 ||
             entry->n_children > AIMEE_IR_MAX_BLOCKS || (entry->n_children && !entry->children))
            continue;
         functions = entry->children;
         count = entry->n_children;
      }
      for (int j = 0; j < count; j++)
      {
         const aimee_tool_t *function = &functions[j];
         if (function->kind != AIMEE_TOOL_FUNCTION || !function->name ||
             strcmp(function->name, name))
            continue;
         if (found)
            return NULL; /* An ambiguous catalog cannot select an executor. */
         found = function;
      }
   }
   return found;
}

int aimee_ir_request_admit(const aimee_request_t *request)
{
   if (!request || request->n_system < 0 || request->n_messages < 0 || request->n_tools < 0 ||
       request->n_system > AIMEE_IR_MAX_BLOCKS || request->n_messages > AIMEE_IR_MAX_BLOCKS ||
       request->n_tools > AIMEE_IR_MAX_BLOCKS || (request->n_system && !request->system) ||
       (request->n_messages && !request->messages) || (request->n_tools && !request->tools))
      return -1;
   if ((request->system_scalar != 0 && request->system_scalar != 1) ||
       request->frontend < AIMEE_WIRE_UNKNOWN || request->frontend > AIMEE_WIRE_RESPONSES ||
       request->cache_policy < AIMEE_CACHE_DEFAULT ||
       request->cache_policy > AIMEE_CACHE_STABLE_PREFIX ||
       request->tool_choice < AIMEE_TOOL_CHOICE_UNSET ||
       request->tool_choice > AIMEE_TOOL_CHOICE_TOOL ||
       (request->tool_choice == AIMEE_TOOL_CHOICE_TOOL &&
        (!request->tool_choice_name || !request->tool_choice_name[0])) ||
       (request->has_max_tokens && request->max_tokens < 1) ||
       (request->has_temperature && !isfinite(request->temperature)) ||
       (request->has_top_p && !isfinite(request->top_p)) || request->n_stop < 0 ||
       request->n_stop > AIMEE_IR_MAX_BLOCKS || (request->n_stop && !request->stop_sequences) ||
       (request->prompt_cache_options && (!cJSON_IsObject(request->prompt_cache_options) ||
                                          !aimee_ir_json_unique(request->prompt_cache_options))) ||
       (request->thinking &&
        (!cJSON_IsObject(request->thinking) || !aimee_ir_json_unique(request->thinking))) ||
       (request->output_format.schema && !aimee_ir_json_unique(request->output_format.schema)) ||
       request->output_format.kind < AIMEE_OUTPUT_UNSET ||
       request->output_format.kind > AIMEE_OUTPUT_JSON_SCHEMA ||
       request->output_format.strict < AIMEE_STRICT_UNSET ||
       request->output_format.strict > AIMEE_STRICT_TRUE ||
       (request->output_format.kind == AIMEE_OUTPUT_JSON_SCHEMA &&
        !cJSON_IsObject(request->output_format.schema)))
      return -1;
   for (int i = 0; i < request->n_stop; i++)
      if (!request->stop_sequences[i])
         return -1;
   if (request->reasoning_effort < AIMEE_EFFORT_UNSET ||
       request->reasoning_effort > AIMEE_EFFORT_MAX ||
       (request->reasoning_summary && strcmp(request->reasoning_summary, "auto") &&
        strcmp(request->reasoning_summary, "concise") &&
        strcmp(request->reasoning_summary, "detailed")))
      return -1;
   for (int i = 0; i < request->n_system; i++)
      if (!aimee_ir_block_valid(&request->system[i]) ||
          request->system[i].type == AIMEE_BLK_TOOL_USE ||
          request->system[i].type == AIMEE_BLK_TOOL_RESULT)
         return -1;
   for (int i = 0; i < request->n_messages; i++)
   {
      const aimee_message_t *message = &request->messages[i];
      const char *role = message->role;
      if (!role ||
          (strcmp(role, "system") && strcmp(role, "developer") && strcmp(role, "user") &&
           strcmp(role, "assistant") && strcmp(role, "tool")) ||
          message->n_blocks < 0 || message->n_blocks > AIMEE_IR_MAX_BLOCKS ||
          (message->n_blocks && !message->blocks))
         return -1;
      if ((message->content_scalar != 0 && message->content_scalar != 1) ||
          (message->compaction_boundary != 0 && message->compaction_boundary != 1))
         return -1;
      for (int j = 0; j < message->n_blocks; j++)
      {
         const aimee_block_t *block = &message->blocks[j];
         if (!aimee_ir_block_valid(block) ||
             (block->type == AIMEE_BLK_TOOL_USE && strcmp(role, "assistant")) ||
             (block->type == AIMEE_BLK_TOOL_RESULT && strcmp(role, "user") && strcmp(role, "tool")))
            return -1;
      }
   }
   for (int i = 0; i < request->n_tools; i++)
      if (!aimee_ir_tool_valid(&request->tools[i]))
         return -1;
   return 0;
}

/* Owned assembly of canonical model deltas. Provider parsing and native framing
 * stay outside this consumer; no text/native-message history reconstruction. */
#define IR_BUILDER_MAX_BYTES (16u * 1024u * 1024u)
struct aimee_ir_builder_buffer
{
   size_t length, capacity;
};
struct aimee_ir_builder_storage
{
   char *arguments;
   struct aimee_ir_builder_buffer args, text, signature;
   unsigned char stopped;
};
int aimee_ir_response_builder_closed_prefix(const aimee_ir_response_builder_t *builder)
{
   if (!builder || !builder->storage)
      return 0;
   int count = 0;
   while (count < builder->response.n_content && builder->storage[count].stopped)
      count++;
   return count;
}

void aimee_ir_response_builder_free(aimee_ir_response_builder_t *builder)
{
   if (!builder)
      return;
   for (int i = 0; i < builder->response.n_content; i++)
      free(builder->storage[i].arguments);
   free(builder->storage);
   aimee_response_free(&builder->response);
   memset(builder, 0, sizeof *builder);
}
static int builder_append_buffer(aimee_ir_response_builder_t *builder, char **destination,
                                 struct aimee_ir_builder_buffer *buffer, const char *text)
{
   if (!text)
      return 0;
   size_t add = strlen(text);
   if (add > IR_BUILDER_MAX_BYTES || builder->bytes > IR_BUILDER_MAX_BYTES - add)
      return -1;
   size_t required = buffer->length + add + 1;
   if (required > buffer->capacity)
   {
      size_t capacity = buffer->capacity ? buffer->capacity : 64;
      while (capacity < required)
         capacity =
             capacity > (IR_BUILDER_MAX_BYTES + 1) / 2 ? IR_BUILDER_MAX_BYTES + 1 : capacity * 2;
      char *copy = realloc(*destination, capacity);
      if (!copy)
         return -1;
      *destination = copy;
      buffer->capacity = capacity;
   }
   memcpy(*destination + buffer->length, text, add + 1);
   buffer->length += add;
   builder->bytes += add;
   return 0;
}
/* Identifiers and redacted payloads arrive once, unlike streamed fragments. */
static int builder_append(aimee_ir_response_builder_t *builder, char **destination,
                          const char *text)
{
   struct aimee_ir_builder_buffer buffer = {0};
   if (*destination)
      return -1;
   return builder_append_buffer(builder, destination, &buffer, text);
}
/* A native final item can repeat metadata first observed at block start.
 * Identity and ciphertext are complete values, not stream text fragments. */
static int builder_retain(aimee_ir_response_builder_t *builder, char **destination,
                          const char *value)
{
   if (!value)
      return 0;
   return *destination ? (strcmp(*destination, value) ? -1 : 0)
                       : builder_append(builder, destination, value);
}
static int builder_grow(aimee_ir_response_builder_t *builder)
{
   if ((size_t)builder->response.n_content < builder->capacity)
      return 0;
   size_t capacity = builder->capacity ? builder->capacity * 2 : 4;
   if (capacity > AIMEE_IR_MAX_BLOCKS)
      capacity = AIMEE_IR_MAX_BLOCKS;
   if (capacity <= builder->capacity)
      return -1;
   aimee_block_t *blocks = calloc(capacity, sizeof *blocks);
   struct aimee_ir_builder_storage *storage = calloc(capacity, sizeof *storage);
   if (!blocks || !storage)
   {
      free(blocks);
      free(storage);
      return -1;
   }
   size_t count = (size_t)builder->response.n_content;
   if (count)
   {
      memcpy(blocks, builder->response.content, count * sizeof *blocks);
      memcpy(storage, builder->storage, count * sizeof *storage);
   }
   free(builder->response.content);
   free(builder->storage);
   builder->response.content = blocks;
   builder->storage = storage;
   builder->capacity = capacity;
   return 0;
}
int aimee_ir_response_builder_apply(aimee_ir_response_builder_t *builder,
                                    const aimee_delta_t *delta)
{
   if (!builder || !delta || builder->complete)
      return -1;
   if (delta->refusal &&
       (delta->type != AIMEE_DELTA_TURN_STOP || delta->stop_reason != AIMEE_STOP_CONTENT_FILTER ||
        !aimee_refusal_details_valid(delta->refusal)))
      return -1;
   if (delta->message_group &&
       (delta->message_group < 1 || delta->message_group > AIMEE_IR_MAX_BLOCKS ||
        delta->type != AIMEE_DELTA_BLOCK_START || delta->kind != AIMEE_BLK_TEXT))
      return -1;
   if ((delta->thinking_id || delta->thinking_encrypted_content) &&
       (delta->kind != AIMEE_BLK_THINKING ||
        (delta->type != AIMEE_DELTA_BLOCK_START && delta->type != AIMEE_DELTA_BLOCK_DELTA)))
      return -1;
   if (delta->type == AIMEE_DELTA_TURN_START)
   {
      if (builder->started)
         return -1;
      builder->response.role = strdup("assistant");
      if (!builder->response.role)
         return -1;
      builder->started = 1;
      return 0;
   }
   if (!builder->started)
      return -1;
   if (delta->type == AIMEE_DELTA_ERROR)
   {
      builder->response.error_message =
          strdup(delta->error_message ? delta->error_message : "Provider stream failed");
      if (!builder->response.error_message)
         return -1;
      builder->response.stop_reason = AIMEE_STOP_ERROR;
      builder->complete = 1;
      return 0;
   }
   if (delta->type == AIMEE_DELTA_TURN_STOP)
   {
      for (int i = 0; i < builder->response.n_content; i++)
         if (!builder->storage[i].stopped)
            return -1;
      if (delta->refusal)
      {
         size_t size = sizeof *delta->refusal +
                       (delta->refusal->category ? strlen(delta->refusal->category) + 1 : 0) +
                       (delta->refusal->explanation ? strlen(delta->refusal->explanation) + 1 : 0);
         if (size > IR_BUILDER_MAX_BYTES || builder->bytes > IR_BUILDER_MAX_BYTES - size ||
             !(builder->response.refusal = aimee_refusal_details_clone(delta->refusal)))
            return -1;
         builder->bytes += size;
      }
      builder->response.stop_reason = delta->stop_reason;
      builder->response.raw_stop_reason =
          delta->raw_stop_reason ? strdup(delta->raw_stop_reason) : NULL;
      if (delta->raw_stop_reason && !builder->response.raw_stop_reason)
         return -1;
      builder->response.usage_in = delta->usage_in;
      builder->response.usage_out = delta->usage_out;
      builder->response.usage_cache_read = delta->usage_cache_read;
      builder->response.usage_cache_write = delta->usage_cache_write;
      builder->response.usage_reasoning = delta->usage_reasoning;
      builder->response.usage_unobserved = delta->usage_unobserved;
      if (aimee_ir_response_admit(&builder->response))
         return -1;
      builder->complete = 1;
      return 0;
   }
   int index = delta->block_id;
   if (index < 0 || index >= AIMEE_IR_MAX_BLOCKS)
      return -1;
   if (delta->type == AIMEE_DELTA_BLOCK_START)
   {
      if ((delta->kind != AIMEE_BLK_THINKING &&
           (delta->signature_delta || delta->redacted_content)) ||
          (delta->kind == AIMEE_BLK_TOOL_USE && delta->text_delta) ||
          (delta->kind != AIMEE_BLK_TOOL_USE &&
           (delta->tool_id || delta->tool_name || delta->tool_namespace || delta->tool_input ||
            delta->tool_args_delta)))
         return -1;
      if (index != builder->response.n_content ||
          (delta->kind != AIMEE_BLK_TEXT && delta->kind != AIMEE_BLK_THINKING &&
           delta->kind != AIMEE_BLK_TOOL_USE) ||
          builder_grow(builder))
         return -1;
      aimee_block_t *block = &builder->response.content[builder->response.n_content++];
      block->type = delta->kind;
      block->message_group = delta->message_group;
      if (delta->kind == AIMEE_BLK_TOOL_USE)
      {
         if (!delta->tool_id || !*delta->tool_id || !delta->tool_name || !*delta->tool_name ||
             (delta->tool_input && !cJSON_IsObject(delta->tool_input)) ||
             builder_append(builder, &block->tool_id, delta->tool_id) ||
             builder_append(builder, &block->tool_name, delta->tool_name) ||
             builder_append(builder, &block->tool_namespace, delta->tool_namespace))
            return -1;
         if (delta->tool_input)
         {
            char *json = cJSON_PrintUnformatted(delta->tool_input);
            if (!json)
               return -1;
            size_t size = strlen(json);
            free(json);
            if (size > IR_BUILDER_MAX_BYTES || builder->bytes > IR_BUILDER_MAX_BYTES - size)
               return -1;
            builder->bytes += size;
            block->tool_input = cJSON_Duplicate(delta->tool_input, 1);
            if (!block->tool_input)
               return -1;
         }
      }
      else if (builder_append_buffer(builder, &block->text, &builder->storage[index].text,
                                     delta->text_delta ? delta->text_delta : "") ||
               builder_append_buffer(builder, &block->thinking_signature,
                                     &builder->storage[index].signature, delta->signature_delta) ||
               builder_append(builder, &block->thinking_redacted, delta->redacted_content) ||
               builder_retain(builder, &block->thinking_id, delta->thinking_id) ||
               builder_retain(builder, &block->thinking_encrypted_content,
                              delta->thinking_encrypted_content))
         return -1;
      return 0;
   }
   if (index >= builder->response.n_content || builder->storage[index].stopped)
      return -1;
   aimee_block_t *block = &builder->response.content[index];
   if (delta->type == AIMEE_DELTA_BLOCK_STOP)
   {
      if (block->type == AIMEE_BLK_TOOL_USE)
      {
         if (builder->storage[index].arguments && *builder->storage[index].arguments)
         {
            cJSON *input = aimee_ir_json_parse_frame(builder->storage[index].arguments,
                                                     strlen(builder->storage[index].arguments));
            if (!cJSON_IsObject(input))
            {
               cJSON_Delete(input);
               return -1;
            }
            cJSON_Delete(block->tool_input);
            block->tool_input = input;
         }
         if (!cJSON_IsObject(block->tool_input))
            return -1;
      }
      builder->storage[index].stopped = 1;
      return 0;
   }
   if (delta->type != AIMEE_DELTA_BLOCK_DELTA || delta->kind != block->type)
      return -1;
   if (delta->tool_args_delta)
   {
      if (block->type != AIMEE_BLK_TOOL_USE ||
          (block->tool_input && cJSON_GetArraySize(block->tool_input) && *delta->tool_args_delta) ||
          builder_append_buffer(builder, &builder->storage[index].arguments,
                                &builder->storage[index].args, delta->tool_args_delta))
         return -1;
   }
   if (delta->text_delta && (block->type != AIMEE_BLK_TEXT && block->type != AIMEE_BLK_THINKING))
      return -1;
   if ((delta->signature_delta || delta->redacted_content) && block->type != AIMEE_BLK_THINKING)
      return -1;
   if (builder_append_buffer(builder, &block->text, &builder->storage[index].text,
                             delta->text_delta) ||
       builder_append_buffer(builder, &block->thinking_signature,
                             &builder->storage[index].signature, delta->signature_delta))
      return -1;
   if (builder_retain(builder, &block->thinking_id, delta->thinking_id) ||
       builder_retain(builder, &block->thinking_encrypted_content,
                      delta->thinking_encrypted_content))
      return -1;
   if (delta->redacted_content)
   {
      if (block->thinking_redacted ||
          builder_append(builder, &block->thinking_redacted, delta->redacted_content))
         return -1;
   }
   return 0;
}

/* Keep exact ordered TEXT/opaque pairs through generic canonical transforms. */
int aimee_ir_original_inputs_preserved(const aimee_request_t *before, const aimee_request_t *after)
{
   if (!before || !after)
      return 0;
   const aimee_request_t *requests[] = {before, after};
   for (int x = 0; x < 2; x++)
   {
      const aimee_request_t *q = requests[x];
      if (q->n_messages < 0 || q->n_messages > AIMEE_IR_MAX_BLOCKS ||
          (q->n_messages && !q->messages))
         return 0;
      for (int i = 0; i < q->n_messages; i++)
      {
         const aimee_message_t *m = &q->messages[i];
         if (!m->role || m->n_blocks < 0 || m->n_blocks > AIMEE_IR_MAX_BLOCKS ||
             (m->n_blocks && !m->blocks))
            return 0;
      }
   }
   size_t n = 0, k = 0;
   const aimee_block_t **pairs = NULL;
   for (int i = 0; i < before->n_messages; i++)
      for (int j = 0; j < before->messages[i].n_blocks; j++)
      {
         const aimee_block_t *b = &before->messages[i].blocks[j];
         if (!b->input_attachment)
            continue;
         if (n >= AIMEE_IR_MAX_BLOCKS || strcmp(before->messages[i].role, "user") ||
             b->type != AIMEE_BLK_TEXT || !b->text ||
             !aimee_ir_input_attachment_shape_valid(b->input_attachment))
         {
            free(pairs);
            return 0;
         }
         if (!pairs)
         {
            pairs = calloc(AIMEE_IR_MAX_BLOCKS, sizeof *pairs);
            if (!pairs)
               return 0;
         }
         pairs[n++] = b;
      }
   for (int i = 0; i < after->n_messages; i++)
      for (int j = 0; j < after->messages[i].n_blocks; j++)
      {
         const aimee_block_t *b = &after->messages[i].blocks[j];
         if (!b->input_attachment)
            continue;
         if (k >= n || strcmp(after->messages[i].role, "user") || b->type != AIMEE_BLK_TEXT ||
             !b->text || strcmp(pairs[k]->text, b->text) ||
             !cJSON_Compare(pairs[k]->input_attachment, b->input_attachment, 1))
         {
            free(pairs);
            return 0;
         }
         k++;
      }
   free(pairs);
   return n == k;
}
