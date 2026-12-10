/* Verify a Mode 2 BIN against the iec-60908b EDC/ECC code vendored in PCSX-Redux (independent of
 * mkdisc.py): regenerate every sector, check every EDC, and corrupt 2 bytes per sector to prove the
 * ECC repairs them. Build and run: tools/disc/edccheck.sh build/disc/cirno.bin */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "edcecc.h"
#include "correct.h"
int main(int argc, char** argv) {
    FILE* f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f) / 2352; rewind(f);
    uint8_t s[2352], r[2352]; long bad_regen = 0, bad_edc = 0, bad_fix = 0, fixed = 0;
    srand(1);
    for (long i = 0; i < n; i++) {
        fread(s, 1, 2352, f);
        memcpy(r, s, 2352); memset(r + 2072, 0, 280);       /* wipe EDC + ECC, regenerate */
        compute_edcecc(r);
        if (memcmp(r, s, 2352)) { if (bad_regen++ < 5) printf("sector %ld: regenerated EDC/ECC differ\n", i); }
        if (!check_edc(s)) { if (bad_edc++ < 5) printf("sector %ld: EDC check fails\n", i); }
        /* corrupt 2 random bytes in the user data; the ECC must repair them */
        memcpy(r, s, 2352);
        for (int k = 0; k < 2; k++) r[24 + rand() % 2048] ^= 1 + rand() % 255;
        if (correct_sector(r) && !memcmp(r, s, 2352)) fixed++; else if (bad_fix++ < 5) printf("sector %ld: ECC repair failed\n", i);
    }
    printf("%ld sectors: %ld regen mismatches, %ld EDC failures, %ld/%ld corrupted sectors repaired by ECC\n",
           n, bad_regen, bad_edc, fixed, n);
    return (bad_regen || bad_edc || bad_fix) ? 1 : 0;
}
