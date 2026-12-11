#ifndef AIMEE_TEST_SUITE_RUNNER_H
#define AIMEE_TEST_SUITE_RUNNER_H

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct
{
   const char *name;
   int (*fn)(void);
} aimee_subtest_t;

static inline int aimee_run_subtests(const aimee_subtest_t *tests, size_t count)
{
   int failures = 0;
   for (size_t i = 0; i < count; i++)
   {
      fflush(stdout);
      fflush(stderr);
      pid_t pid = fork();
      if (pid < 0)
      {
         perror("fork");
         return 1;
      }
      if (pid == 0)
      {
         int rc = tests[i].fn();
         fflush(stdout);
         fflush(stderr);
         _exit(rc == 0 ? 0 : 1);
      }
      int status = 0;
      while (waitpid(pid, &status, 0) < 0)
      {
         if (errno != EINTR)
         {
            perror("waitpid");
            return 1;
         }
      }
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
      {
         fprintf(stderr, "FAIL: subtest %s (status=%d)\n", tests[i].name, status);
         failures++;
      }
   }
   return failures == 0 ? 0 : 1;
}

#endif
