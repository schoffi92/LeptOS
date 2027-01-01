/*
 * mgf_sort.c - comparing texts the way people sort them: lists sort their
 * columns with it, trees their items (mgf_list.c, mgf_tree.c).
 *
 * Co-op piece (MGF W4): Istvan's first try reviewed; finished by Claude at
 * his request, for him to check. The comparison itself is in namecmp.h now,
 * for the programs without MGF (the desktop, the file dialog) too.
 */
#include "mgf_internal.h"
#include "namecmp.h"

/*
 * mgf_compare_natural - like strcmp, but as a person orders names.
 *
 * Returns < 0 if a comes first, > 0 if b does, 0 only if they are the
 * same text. NULL counts as "".
 *
 * The rules, walking both texts from the start:
 *
 *   1. Letters are compared case aside: 'a' and 'A' are equal here
 *      and so are 'o' and an accented one (Latin letters).
 *
 *   2. A run of digits in both texts at the same place compares as a
 *      number: "file2" < "file10" (2 < 10), "a07" == "a7" by value.
 *      Leading zeros do not make it bigger. Runs may be longer than
 *      fits in an int or a long ("x123456789012345678901234"): compare
 *      them without converting (skip the zeros; the longer run is the
 *      bigger number; same length: digit by digit).
 *
 *   3. A digit against a non-digit: the digit comes first ("1a" < "a"),
 *      as plain character order already gives for ASCII letters.
 *
 *   4. A text that runs out first is smaller: "file" < "file2".
 *
 *   5. Ties: if the rules above find no difference ("a07" and "a7",
 *      "Rat" and "rat"), return strcmp(a, b), so the order is always the
 *      same: "a07" before "a7", "Rat" before "rat" (capitals come before
 *      small letters in ASCII). 0 only when the texts are identical.
 *
 * Examples (mgftest checks these):
 *   "file2"  <  "file10"        "File3"  <  "file10"
 *   "a"      <  "B"             "b"      >  "A"
 *   "x9"     <  "x09y"          (9 == 09, then x9 runs out first)
 *   "img12b" <  "img12c"        "v1.10"  >  "v1.9"
 *   ""       <  "a"             NULL     == ""
 *   "Rat"    <  "rat" (tie broken by strcmp)
 *   "99999999999999999999" < "100000000000000000000"
 *
 * Done when mgftest's "natural:" checks pass; the lists' and trees'
 * sorting checks use it too.
 */
int mgf_compare_natural(const char *a, const char *b)
{
    return name_compare(a ? a : "", b ? b : "");    /* NULL counts as "" */
}
