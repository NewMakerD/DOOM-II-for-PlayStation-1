/* i_main.c - PlayStation entry point */
#include "doomdef.h"
#include "d_main.h"
#include "psx.h"
#include <libapi.h>

int main(void)
{
    ResetCallback();
    D_DoomMain();
    return 0;
}
