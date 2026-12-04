/* histsearch_test.c -- the fuzzy matcher of Ctrl-R: `make -f posix.mk check-unit`. */

#include <stdio.h>
#include <string.h>
#include "histsearch.h"
static int fails;
static void t(const char *q, const char *l, int want) {
  unsigned char m[64]; int s = vash_hs_match(q, l, m, sizeof m);
  if ((s > 0) != want) { printf("FAIL q=%-10s line=%-28s score=%d want %d\n", q, l, s, want); fails++; }
}
static void better(const char *q, const char *a, const char *b) {
  int sa = vash_hs_match(q, a, NULL, 0), sb = vash_hs_match(q, b, NULL, 0);
  if (sa <= sb) { printf("FAIL rank q=%s: %s (%d) should beat %s (%d)\n", q, a, sa, b, sb); fails++; }
}
int main(void) {
  t("", "anything", 1); t("gco", "git checkout main", 1); t("chk", "git checkout main", 1); t("chk", "git commit -m fix", 0);
  t("mk te", "make test", 1); t("te mk", "make test", 1); t("'stat", "git status", 1); t("'sat", "git status", 0);
  t("^ls", "ls -la", 1); t("^ls", "false ls", 0); t("tmp$", "ls /tmp", 1); t("tmp$", "ls /tmp/x", 0);
  t("!git", "ls", 1); t("!git", "git ls", 0); t("ls !tmp", "ls /tmp", 0); t("ls !tmp", "ls /home", 1);
  t("GIT", "git status", 0); t("Git", "Git status", 1); t("git", "GIT status", 1);
  t("abc", "ab", 0); t("é", "caf\xc3\xa9", 1); t("zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", "z", 0);
  t("a b", "a", 0); t("   ", "x", 1); t("!", "x", 0); t("!", "a!b", 1); t("^", "x", 0); t("$", "x", 0);
  better("gs", "git status", "grep -rn something"); better("mk", "make", "xxxxmxxxxkxxxx"); better("git", "git", "a git thing that is long");
  better("'ab", "ab", "a b ab x"); better("ca", "cat file", "some cat");
  unsigned char m[16]; vash_hs_match("gs", "git status", m, sizeof m);
  if (!(m[0] && m[4] && m[1] == 0)) { printf("FAIL marks %d%d%d%d%d\n", m[0], m[1], m[2], m[3], m[4]); fails++; }
  printf("%d failed\n", fails); return fails != 0;
}
