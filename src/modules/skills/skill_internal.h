/* skill_internal.h: private helpers shared across src/modules/skills/ translation units. */
#ifndef AIMEE_SKILL_INTERNAL_H
#define AIMEE_SKILL_INTERNAL_H 1

#include <aimee/skills/skill.h>
#include <stddef.h>

typedef enum
{
   SKILL_SOURCE_NONE = 0,
   SKILL_SOURCE_PROJECT,
   SKILL_SOURCE_USER,
   SKILL_SOURCE_BUNDLED,
} skill_source_t;

int skill_resolve_path(const char *project_root, const char *name, char *buf, size_t bufsz,
                       skill_source_t *source_out);
void skill_set_err(char *errbuf, size_t errbuf_len, const char *msg);
char *skill_read_file(const char *path);
char *skill_inject_content(const char *base_prompt, const char *skill_name,
                           const char *skill_content);

#endif /* AIMEE_SKILL_INTERNAL_H */
