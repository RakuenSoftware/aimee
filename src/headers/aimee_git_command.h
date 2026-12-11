#ifndef AIMEE_GIT_COMMAND_H
#define AIMEE_GIT_COMMAND_H
#include <ctype.h>
#include <string.h>

/* One segment's words: 1 = "aimee git <sub> ...", 2 = "cd [--] <dir>",
 * 0 = anything else. Rejects redirections, expansions and every operator; the
 * caller has already split on "&&" outside quotes. */
static inline int aimee_git_command_segment(const char *p, const char *end)
{
   int count = 0, cd = 0, cd_dirs = 0, cd_dashes = 0;
   while (p < end)
   {
      while (p < end && (*p == ' ' || *p == '\t'))
         p++;
      if (p >= end)
         break;
      /* Allow harmless stderr-to-stdout merge ("2>&1") after an aimee git
       * subcommand; reject all other redirections. */
      if (!cd && count >= 3 && (size_t)(end - p) >= 4 && memcmp(p, "2>&1", 4) == 0 &&
          (p + 4 == end || p[4] == ' ' || p[4] == '\t'))
      {
         p += 4;
         continue;
      }
      char word[4096];
      size_t n = 0;
      char quote = 0;
      while (p < end && (quote || (*p != ' ' && *p != '\t')))
      {
         char c = *p++;
         if (c == '\n' || c == '\r' || c == '$' || c == '`' || c == '\\')
            return 0;
         if (!quote && (c == '\'' || c == '"'))
         {
            quote = c;
            continue;
         }
         if (quote && c == quote)
         {
            quote = 0;
            continue;
         }
         if (!quote && strchr(";&|<>()*?[]{}", c))
            return 0;
         if (n + 1 >= sizeof(word))
            return 0;
         word[n++] = c;
      }
      if (quote)
         return 0;
      word[n] = '\0';
      if (count == 0)
      {
         const char *base = strrchr(word, '/');
         if (strcmp(word, "cd") == 0)
            cd = 1;
         else if (strcmp(base ? base + 1 : word, "aimee") != 0)
            return 0;
      }
      else if (cd)
      {
         if (cd_dirs == 0 && cd_dashes == 0 && strcmp(word, "--") == 0)
            cd_dashes = 1;
         else if (n == 0 || (word[0] == '-' && !cd_dashes) || ++cd_dirs > 1)
            return 0;
      }
      else if (count == 1 && strcmp(word, "git") != 0)
         return 0;
      count++;
   }
   if (cd)
      return cd_dirs == 1 ? 2 : 0;
   return count >= 3 ? 1 : 0;
}

/* Aimee Git owns target resolution and mutation policy. Native hooks must not
 * reinterpret its arguments as a raw git invocation in the session checkout.
 * Accepts "aimee git ..." commands, optionally joined by "&&" with each other
 * and with "cd <dir>" (agents are told to chain with "&&" and to cd into their
 * worktree: "cd <worktree> && aimee git push" was refused as a raw push).
 * Every other compound, redirection and expansion is rejected; this is
 * deliberately a narrow recognizer, not a shell evaluator. */
static inline int aimee_git_command(const char *command)
{
   if (!command)
      return 0;
   int git = 0;
   const char *start = command;
   char quote = 0;
   for (const char *p = command;; p++)
   {
      if (*p && quote)
      {
         if (*p == quote)
            quote = 0;
         continue;
      }
      if (*p == '\'' || *p == '"')
      {
         quote = *p;
         continue;
      }
      if (*p && !(p[0] == '&' && p[1] == '&'))
         continue;
      int kind = aimee_git_command_segment(start, p);
      if (kind == 0)
         return 0;
      git |= kind == 1;
      if (!*p)
         break;
      p++; /* the second '&' */
      start = p + 1;
   }
   return git;
}
#endif
