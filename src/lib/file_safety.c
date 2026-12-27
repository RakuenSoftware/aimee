/* file_safety.c: read-before-write tracking and stale-edit detection.
 * Delegates FNV-1a file hashing and substring scan to ouroboros/codec/fnv.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aimee.h"
#include <ouroboros/codec/fnv.h>

uint64_t file_content_hash(const char *path)
{
   return ouro_file_fnv1a64(path);
}

int file_contains_substring(const char *path, const char *needle)
{
   return ouro_file_contains_substring(path, needle, 0);
}

int session_path_was_read(const session_state_t *state, const char *abs_path)
{
   if (!state || !abs_path)
      return 0;
   for (int i = 0; i < state->read_path_count; i++)
      if (strcmp(state->read_paths[i], abs_path) == 0)
         return 1;
   return 0;
}

uint64_t session_file_hash(const session_state_t *state, const char *abs_path)
{
   if (!state || !abs_path)
      return 0;
   for (int i = 0; i < state->file_hash_count; i++)
      if (strcmp(state->file_hashes[i].path, abs_path) == 0)
         return state->file_hashes[i].content_hash;
   return 0;
}

void session_record_read(session_state_t *state, const char *abs_path)
{
   if (!state || !abs_path || !abs_path[0])
      return;

   if (!session_path_was_read(state, abs_path) && state->read_path_count < MAX_READ_PATHS)
   {
      snprintf(state->read_paths[state->read_path_count], MAX_SEEN_LEN, "%s", abs_path);
      state->read_path_count++;
      state->dirty = 1;
   }

   uint64_t h = file_content_hash(abs_path);
   for (int i = 0; i < state->file_hash_count; i++)
   {
      if (strcmp(state->file_hashes[i].path, abs_path) == 0)
      {
         state->file_hashes[i].content_hash = h;
         state->dirty = 1;
         return;
      }
   }
   if (state->file_hash_count < MAX_FILE_HASHES)
   {
      snprintf(state->file_hashes[state->file_hash_count].path, MAX_SEEN_LEN, "%s", abs_path);
      state->file_hashes[state->file_hash_count].content_hash = h;
      state->file_hash_count++;
      state->dirty = 1;
   }
}
