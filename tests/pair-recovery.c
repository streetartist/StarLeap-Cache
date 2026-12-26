#include "persistent-pair.h"
#include <stdio.h>
#include <string.h>

/* Only the pair's own normal files in the caller's private test directory. */
int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) return 2;
    bool create = !strcmp(argv[1],"create"), cold = !strcmp(argv[1],"cold");
    enum pair_mode mode = create ? PAIR_CREATE : cold ? PAIR_COLD : PAIR_REUSE;
    if (!strcmp(argv[1],"describe")) return starleap_pair_describe();
    if (starleap_pair_start(mode,0,argc==3?strtoull(argv[2],NULL,10):PAIR_SAVED_CAPACITY,false,NULL,NULL)) return 1;
    if (!strcmp(argv[1],"crash")) return 0;
    if (!strcmp(argv[1],"uncertain")) starleap_pair_io_error(true,true);
    return !!starleap_pair_finish(true);
}
