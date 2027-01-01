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
void skill_usage_default(skill_usage_t *out);
int skill_lint_line_value(const char *header, size_t header_len, const char *key, char *out,
                          size_t out_len);
int skill_usage_path_source(const char *project_root, const char *name, char *usage_path,
                            size_t usage_path_len, skill_source_t *source_out);
int skill_project_path(const char *project_root, const char *name, char *path, size_t path_len);
int skill_mkdir_p(const char *path);
int skill_write_text_file(const char *path, const char *content, size_t max_size);
int skill_support_path_ok(const char *file_path);
void skill_set_err(char *errbuf, size_t errbuf_len, const char *msg);
char *skill_read_file(const char *path);
char *skill_inject_content(const char *base_prompt, const char *skill_name,
                           const char *skill_content);

#endif /* AIMEE_SKILL_INTERNAL_H */
