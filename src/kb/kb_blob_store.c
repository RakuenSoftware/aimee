/* kb_blob_store.c: thin shim delegating to ouroboros-platform blob_store.h. */
#include "kb_blob_store.h"

#include "config.h"
#include "kb_doc_hash.h"
#include "kb_paths.h"

#include <ouroboros/platform/blob_store.h>
#include <stdio.h>

const char *kb_blob_store_root(char *out, size_t cap)
{
   if (!out || cap == 0)
      return NULL;
   if (config_present() && config_kb_pdf_blob_dir()[0])
      snprintf(out, cap, "%s", config_kb_pdf_blob_dir());
   else
      snprintf(out, cap, "%s/kb-blobs", kb_default_config_dir());
   return out;
}

int kb_blob_store_put(const void *bytes, size_t n, char *sha_out, size_t sha_cap)
{
   if ((!bytes && n > 0) || !sha_out || sha_cap <= KB_DOC_HASH_HEX_LEN)
      return -1;
   char sha[KB_DOC_HASH_HEX_LEN + 1];
   kb_doc_content_hash((const char *)(bytes ? bytes : ""), (int)n, sha);
   snprintf(sha_out, sha_cap, "%s", sha);

   char root[4096];
   if (!kb_blob_store_root(root, sizeof(root)))
      return -1;
   return ouro_blob_store_put_hex(root, sha, bytes, n);
}

long long kb_blob_store_size(const char *sha)
{
   char root[4096];
   if (!kb_blob_store_root(root, sizeof(root)))
      return -1;
   return ouro_blob_store_size(root, sha);
}

int kb_blob_store_exists(const char *sha)
{
   char root[4096];
   if (!kb_blob_store_root(root, sizeof(root)))
      return -1;
   return ouro_blob_store_exists(root, sha);
}

int kb_blob_store_read(const char *sha, void **out, size_t *n_out)
{
   char root[4096];
   if (!kb_blob_store_root(root, sizeof(root)))
      return -1;
   return ouro_blob_store_read(root, sha, out, n_out);
}

int kb_blob_store_unlink(const char *sha)
{
   char root[4096];
   if (!kb_blob_store_root(root, sizeof(root)))
      return -1;
   return ouro_blob_store_unlink(root, sha);
}

long long kb_blob_store_foreach(kb_blob_visit_fn fn, void *ctx)
{
   char root[4096];
   if (!kb_blob_store_root(root, sizeof(root)))
      return -1;
   return ouro_blob_store_foreach(root, (ouro_blob_visit_fn)fn, ctx);
}
