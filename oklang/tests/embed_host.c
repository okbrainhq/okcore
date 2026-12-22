/* Calls two emitted OkLang functions directly. Both emitted files are compiled
 * with -DOK_NO_MAIN and linked into this one program. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

int ok_fn_parking_fee(int64_t minutes, const char *vehicle, bool member, int64_t *ok_out);
int ok_fn_calc(const char *op, int64_t a, int64_t b, int64_t *ok_out);

int main(void) {
    int64_t r = -1;
    if (ok_fn_parking_fee(130, "car", false, &r) != 0 || r != 1200) return 1;
    r = -1; /* errors leave the result untouched */
    if (ok_fn_parking_fee(INT64_MAX, "car", false, &r) != 1 || r != -1) return 2;
    if (ok_fn_calc("div", 7, 0, &r) != 2 || r != -1) return 3;
    if (ok_fn_calc("mul", -6, 7, &r) != 0 || r != -42) return 4;
    puts("embedded ok");
    return 0;
}
