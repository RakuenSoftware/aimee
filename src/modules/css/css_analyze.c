/* css_analyze.c: thin compatibility shim delegating to ouroboros-codec css.h. */
#include "css_analyze.h"
#include <ouroboros/codec/css.h>

_Static_assert(sizeof(css_declaration_t) == sizeof(ouro_css_declaration_t), "css_decl layout");
_Static_assert(sizeof(css_rule_t) == sizeof(ouro_css_rule_t), "css_rule layout");
_Static_assert(sizeof(css_stylesheet_t) == sizeof(ouro_css_stylesheet_t), "css_stylesheet layout");

css_stylesheet_t *css_analyze(const char *text, size_t len)
{
   return (css_stylesheet_t *)ouro_css_analyze(text, len);
}

void css_stylesheet_free(css_stylesheet_t *ss)
{
   ouro_css_stylesheet_free((ouro_css_stylesheet_t *)ss);
}

int css_extract_class_tokens(const char *text, size_t len, char (*out)[CSS_CLASS_TOKEN_MAX],
                             int max)
{
   return ouro_css_extract_class_tokens(text, len, out, max);
}
