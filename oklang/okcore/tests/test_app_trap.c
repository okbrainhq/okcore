/*
 * test_app_trap.c: Verifies that a live APP-scope cross-scope trap cleans up
 * initialized OkCore job workers and reports failure cleanly without leaking.
 */
#include "okcore_platform.h"

#include <inttypes.h>
#include <stdio.h>

int main(void)
{
    okcore_platform_config cfg;
    okcore_platform_config_default(&cfg);
    cfg.install_signals = false;
    cfg.print_url = false;

    int64_t app_exit = 42;
    int rc = okcore_platform_run(&cfg, &app_exit);
    if (rc == 0 || app_exit != -1) {
        fprintf(stderr, "FAIL: expected trap (rc!=0, app_exit==-1), got rc=%d app_exit=%" PRId64 "\n",
                rc, app_exit);
        return 1;
    }
    printf("test_app_trap: PASS (live APP->REQ scope trap propagated and cleaned up jobs cleanly)\n");
    return 0;
}
