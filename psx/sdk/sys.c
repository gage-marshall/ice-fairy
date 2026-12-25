#include "gpu.h"
#include "sys.h"

/* The monitor points the exception vector at itself (j into its kernel gap, 0x8000C160..0x8000DFFF);
   the kernel's own stub there does not jump. */
int monitor_present(void)
{
    u32 i = *(volatile u32 *)0x80000080, t;

    if (i >> 26 != 2)
        return 0;
    t = 0x80000000 | (i & 0x03FFFFFF) << 2;
    return t >= 0x8000C160 && t < 0x8000E000;
}
