/* text.c: text similarity, stemming, tokenization, and search utilities.
 * Delegates UTF-8 and search tokenization helpers to ouroboros/codec/text.h. */
#include "aimee.h"
#include <ouroboros/codec/text.h>

/* Split a reasoning preamble off the front of a model response. See util.h. */
const char *text_split_reasoning_prefix(const char *text, const char **reasoning,
                                        size_t *reasoning_len)
{
   if (reasoning)
      *reasoning = NULL;
   if (reasoning_len)
      *reasoning_len = 0;
   if (!text)
      return NULL;

   const char *p = text;
   while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t')
      p++;

   if (strncmp(p, "</think>", 8) == 0)
   {
      const char *answer = p + 8;
      while (*answer == '\n' || *answer == '\r' || *answer == ' ' || *answer == '\t')
         answer++;
      return answer;
   }

   if (strncmp(p, "<think>", 7) != 0)
      return text;

   const char *open = p + 7;
   const char *close = strstr(open, "</think>");
   if (!close)
      return text;

   if (reasoning)
      *reasoning = open;
   if (reasoning_len)
      *reasoning_len = (size_t)(close - open);

   const char *answer = close + 8;
   while (*answer == '\n' || *answer == '\r' || *answer == ' ' || *answer == '\t')
      answer++;
   return answer;
}

void text_trim_partial_utf8(char *s)
{
   ouro_utf8_trim_partial(s);
}

size_t text_sanitize_utf8(char *s)
{
   return ouro_utf8_sanitize(s);
}

int text_is_valid_utf8(const char *s)
{
   return ouro_utf8_is_valid(s);
}

size_t text_utf8_chunk_len(const char *s, size_t remaining, size_t max_bytes)
{
   return ouro_utf8_chunk_len(s, remaining, max_bytes);
}

int split_camel_case(const char *s, char **out, int max_parts)
{
   return ouro_split_camel_case(s, out, max_parts);
}

int tokenize_for_search(const char *text, char **out, int max_tokens)
{
   return ouro_tokenize_for_search(text, out, max_tokens);
}
