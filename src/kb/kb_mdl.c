/* kb_mdl.c: thin compatibility shim delegating to ouroboros-codec mdl.h. */
#include "kb_mdl.h"
#include <ouroboros/codec/mdl.h>

_Static_assert(sizeof(kb_mdl_score_t) == sizeof(ouro_mdl_score_t), "mdl_score layout");

int kb_mdl_score(const char *candidate, const char *evidence, kb_mdl_score_t *out)
{
   return ouro_mdl_score(candidate, evidence, (ouro_mdl_score_t *)out);
}

int kb_mdl_select(const char *const *candidates, int n, const char *evidence,
                  kb_mdl_score_t *scores)
{
   return ouro_mdl_select(candidates, n, evidence, (ouro_mdl_score_t *)scores);
}

int kb_mdl_select_agreed_cluster(const char *const *candidates, const char *const *clusters, int n,
                                 const char *evidence, int min_agreement, kb_mdl_score_t *scores)
{
   return ouro_mdl_select_agreed_cluster(candidates, clusters, n, evidence, min_agreement,
                                         (ouro_mdl_score_t *)scores);
}
