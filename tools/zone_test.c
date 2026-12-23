/* The heap and the cache when there is not enough of them: what cannot
 * be had is NULL, nothing is written outside the heap, and no call hangs.
 *
 *   cc -O1 -o zone_test tools/zone_test.c common/zone.c \
 *      -Icommon -Ilibretro-common/include -DNQ_HACK && ./zone_test
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmd.h"
#include "common.h"
#include "console.h"
#include "sys.h"
#include "zone.h"

/* What zone.c asks of the rest of the game */
unsigned com_argc;
const char **com_argv;
static int errors_said;
void Sys_Error(const char *error, ...) { (void)error; errors_said++; }
void Con_Printf(const char *fmt, ...) { (void)fmt; }
void Con_DPrintf(const char *fmt, ...) { (void)fmt; }
unsigned COM_CheckParm(const char *parm) { (void)parm; return 0; }
int  Q_atoi(const char *str) { return atoi(str); }
void Cmd_AddCommand(const char *name, xcommand_t function) { (void)name; (void)function; }
int  Cmd_Argc(void) { return 0; }
const char *Cmd_Argv(int arg) { (void)arg; return ""; }

#define HEAP  (1024 * 1024)
#define GUARD 4096

static int failures;
static int fail_calls, fail_size;
static void on_fail(int size) { fail_calls++; fail_size = size; }
#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static unsigned char *mem;

static void guard_check(int line)
{
   int i;
   for (i = 0; i < GUARD; i++)
      if (mem[i] != 0xA5 || mem[GUARD + HEAP + i] != 0xA5)
      {
         fprintf(stderr, "FAIL %d: written outside the heap\n", line);
         failures++;
         return;
      }
}

int main(void)
{
   static cache_user_t item[64], big;
   int i, kept = 0, mark;
   void *p;

   /* Before there is a heap, the zone has nothing to give */
   CHECK(Z_Malloc(64) == NULL);

   mem = (unsigned char *)malloc(HEAP + GUARD * 2);
   if (!mem)
      return 2;
   memset(mem, 0xA5, HEAP + GUARD * 2);
   Memory_Init(mem + GUARD, HEAP);
   mark = Hunk_LowMark();

   /* More than the heap, into a cache with nothing in it */
   p = Cache_Alloc(&big, HEAP * 2);
   CHECK(p == NULL && big.data == NULL);
   guard_check(__LINE__);

   /* Fill it; what does not fit throws the oldest out */
   for (i = 0; i < 64; i++)
   {
      p = Cache_Alloc(&item[i], 64 * 1024);
      CHECK(p != NULL);
      if (p)
         memset(p, i, 64 * 1024);
   }
   for (i = 0; i < 64; i++)
      if (item[i].data)
         kept++;
   CHECK(kept > 0 && kept < 64);
   guard_check(__LINE__);

   /* More than is left once everything is thrown out: all of it goes,
    * the call comes back, and there is no block */
   p = Cache_Alloc(&big, HEAP);
   CHECK(p == NULL && big.data == NULL);
   for (i = 0; i < 64; i++)
      CHECK(item[i].data == NULL);
   guard_check(__LINE__);

   /* It is whole afterwards */
   p = Cache_Alloc(&item[0], 64 * 1024);
   CHECK(p != NULL);
   Cache_Free(&item[0]);
   CHECK(item[0].data == NULL);

   /* Sizes that are not sizes */
   CHECK(Cache_Alloc(&big, 0) == NULL && big.data == NULL);
   CHECK(Cache_Alloc(&big, -5) == NULL && big.data == NULL);
   /* Freeing what is not there is said and survived */
   Cache_Free(&big);

   /* The heap itself: more than it has is NULL and moves nothing */
   Hunk_SetFailHandler(on_fail);
   p = Hunk_Alloc(HEAP * 2);
   CHECK(p == NULL);
   CHECK(Hunk_LowMark() == mark);
   /* (and whoever asked to be told was, once) */
   CHECK(fail_calls == 1 && fail_size >= HEAP * 2);
   Hunk_SetFailHandler(NULL);
   p = Hunk_Alloc(HEAP);
   CHECK(p == NULL);
   CHECK(Hunk_LowMark() == mark);
   guard_check(__LINE__);
   p = Hunk_Alloc(1024);
   CHECK(p != NULL);
   guard_check(__LINE__);

   /* Requests that are not requests: each is said, refused, and leaves
    * the heap where it was */
   mark = Hunk_LowMark();
   CHECK(Hunk_Alloc(-1) == NULL);
   CHECK(Hunk_Alloc(0x7fffffff) == NULL);
   CHECK(Hunk_LowMark() == mark);
   Hunk_FreeToLowMark(-1);
   Hunk_FreeToLowMark(mark + 4096);
   CHECK(Hunk_LowMark() == mark);
   i = Hunk_HighMark();
   CHECK(Hunk_HighAlloc(-1) == NULL);
   CHECK(Hunk_TempAlloc(-1) == NULL);
   Hunk_FreeToHighMark(-1);
   CHECK(Hunk_HighMark() == i || Hunk_HighMark() == 0);
   CHECK(Z_Malloc(-1) == NULL);
   CHECK(Z_Malloc(0x7fffffff) == NULL);
   Z_Free(NULL);
   p = Z_Malloc(64);
   CHECK(p != NULL);
   if (p)
      Z_Free(p);
   Z_CheckHeap();
   Hunk_Check();
   guard_check(__LINE__);

   CHECK(errors_said > 0);
   printf("zone_test: %d failures\n", failures);
   free(mem);
   return failures ? 1 : 0;
}
