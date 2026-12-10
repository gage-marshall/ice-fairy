/*
 * Perfect Math Class.
 *
 * Cirno teaches arithmetic, confidently. Each problem gets two answers: Cirno's, and the GTE's (the
 * PlayStation's geometry coprocessor, doing the sum with one real command: MVMVA adds, GPF and SQR
 * multiply, AVSZ3 averages, RTPS divides). You say who is right: Cirno, the GTE, both or neither.
 * Cirno is often wrong. So is the GTE, honestly: it saturates at 16 bits, its "one third" is 0x555/4096,
 * its divider uses a 17-bit reciprocal estimate, and dividing by zero gives an answer anyway. After
 * each answer, the GTE shows its work: the command, the registers and FLAG.
 *
 * So the comedy is also a GTE accuracy test. Every problem goes to the TTY with the raw registers,
 * and SELECT runs a fixed exam of edge cases and prints a checksum, to compare the emulator with real
 * silicon. -DMATH_TEST answers by itself (always "both") and then runs the exam.
 */
#include "gpu.h"
#include "pad.h"

extern int printf(char *fmt, ...);
extern void draw_cirno(int x, int y, int throwing);     /* frogs.c */
extern void gte_on(void);
extern void gte_add(int a, int b, int c, int *out);
extern void gte_mul(int a, int b, int c, int *out);
extern void gte_sqr(int a, int b, int c, int *out);
extern void gte_avg3(int a, int b, int c, int *out);
extern void gte_div(int a, int b, int c, int *out);

#define NQ      10
#define T_ADD   0
#define T_MUL   1
#define T_SQR   2
#define T_AVG   3
#define T_DIV   4

#define W_CIRNO   0
#define W_GTE     1
#define W_BOTH    2
#define W_NEITHER 3

typedef struct {
    int type, a, b, c;
    int truth, defined;         /* defined: 0 for division by zero */
    int gte, raw[3];            /* the answer register, and out[0..2] as read */
    int cirno, peeked;
    int key;                    /* W_* */
} PROBLEM;

static PROBLEM q;
static char *who_name[4] = { "Cirno", "the GTE", "both", "neither" };

/* ------------------------------------------------------------------------------- formatting */
static char *cat(char *d, char *s) { while (*s) *d++ = *s++; *d = 0; return d; }

static char *cat_int(char *d, int v)
{
    char t[12];
    int k = 0;
    unsigned u = v;

    if (v < 0) {
        *d++ = '-';
        u = -v;
    }
    do { t[k++] = '0' + u % 10; u /= 10; } while (u);
    while (k)
        *d++ = t[--k];
    *d = 0;
    return d;
}

static char *cat_hex(char *d, unsigned v)
{
    int i;
    for (i = 28; i >= 0; i -= 4)
        *d++ = "0123456789ABCDEF"[(v >> i) & 15];
    *d = 0;
    return d;
}

static char *problem_text(char *d, PROBLEM *p)
{
    switch (p->type) {
    case T_ADD: return cat_int(cat(cat_int(d, p->a), " + "), p->b);
    case T_MUL: return cat_int(cat(cat_int(d, p->a), " x "), p->b);
    case T_SQR: return cat(cat_int(d, p->a), " squared");
    case T_AVG: return cat_int(cat(cat_int(cat(cat_int(cat(d, "avg "), p->a), ", "), p->b), ", "), p->c);
    }
    return cat_int(cat(cat_int(d, p->a), " / "), p->b);
}

static char *flag_text(char *d, unsigned f)
{
    static unsigned bit[10] = { 0x00200000, 0x40000000, 0x08000000, 0x01000000, 0x00010000, 0x00040000, 0x00020000, 0x00004000, 0x00001000,
                               0x00002000 };
    static char *name[10] = { "color R clamped", "MAC1 overflow", "MAC1 underflow", "IR1 saturated", "MAC0 overflow", "OTZ clamped",
                             "divide overflow", "SX2 saturated", "IR0 saturated", "SY2 saturated" };
    int i, n = 0;

    d = cat_hex(cat(d, "FLAG "), f);
    for (i = 1; i <= 10; i++)                               /* the colour FIFO bit (GPF) last */
        if (f & bit[i % 10] && n < 2) {
            d = cat(cat(d, n++ ? ", " : ": "), name[i % 10]);
        }
    if (!n)
        d = cat(d, ": all clear");
    return d;
}

/* ---------------------------------------------------------------------------------- the GTE */
static int run_gte(int type, int a, int b, int c, int *raw)
{
    switch (type) {
    case T_ADD: gte_add(a, b, 0, raw); return (short)raw[0];
    case T_MUL: gte_mul(a, b, 0, raw); return (short)raw[0];
    case T_SQR: gte_sqr(a, 0, 0, raw); return (short)raw[0];
    case T_AVG: gte_avg3(a, b, c, raw); return raw[0] & 0xFFFF;
    }
    gte_div(a, b, 0, raw);
    return (short)(raw[0] & 0xFFFF);
}

static int rng(int lo, int hi) { return lo + (int)(rnd() % (hi - lo + 1)); }

static int digits_reversed(int v)
{
    int r = 0, neg = v < 0;
    if (neg) v = -v;
    while (v) { r = r * 10 + v % 10; v /= 10; }
    return neg ? -r : r;
}

static void make_problem(PROBLEM *p, int n)
{
    int quirk = rnd() % 3 == 0, k, s, tries;

    p->type = n < 3 ? (int)(rnd() % 3) : (int)(rnd() % 5);  /* ease in: +, x, squared first */
    p->c = 0;
    p->defined = 1;
    switch (p->type) {
    case T_ADD:
        p->a = quirk ? rng(16500, 32000) : rng(1, 99);
        p->b = quirk ? rng(16500, 32000) : rng(1, 99);
        p->truth = p->a + p->b;
        break;
    case T_MUL:
        p->a = quirk ? rng(150, 250) : rng(2, 12);
        p->b = quirk ? rng(150, 250) : rng(2, 12);
        p->truth = p->a * p->b;
        break;
    case T_SQR:
        p->a = quirk ? rng(182, 250) : rng(2, 20);
        p->truth = p->a * p->a;
        break;
    case T_AVG:
        p->a = rng(1, 30);
        p->b = rng(1, 30);
        p->c = rng(1, 30);
        s = p->a + p->b + p->c;
        p->c += (3 - s % 3) % 3;                            /* a whole-number answer */
        p->truth = (p->a + p->b + p->c) / 3;
        break;
    default:
        if (quirk && rnd() & 1) {
            p->a = rng(1, 20);                              /* the GTE answers anyway */
            p->b = 0;
            p->defined = 0;
            p->truth = 0;
        } else if (quirk) {
            p->b = 1;
            p->a = rng(1100, 3000);
            p->truth = p->a;
        } else {
            p->b = rng(2, 12);
            k = rng(1, 12);
            p->a = p->b * k;
            p->truth = k;
        }
        break;
    }
    p->gte = run_gte(p->type, p->a, p->b, p->c, p->raw);

    /* Cirno: right about two times in five, and wrong with conviction otherwise */
    p->peeked = 0;
    if (p->defined && rnd() % 5 < 2)
        p->cirno = p->truth;
    else
        for (tries = 0; tries < 8; tries++) {
            switch (rnd() % 7) {
            case 0: p->cirno = 9; break;
            case 1: p->cirno = p->truth + 1; break;
            case 2: p->cirno = p->truth - 1; break;
            case 3: p->cirno = digits_reversed(p->truth); break;
            case 4: p->cirno = p->truth * 10; break;
            case 5: p->cirno = p->type == T_SQR ? p->a * 2 : p->a + p->b + p->c; break;     /* wrong operation */
            default:
                p->cirno = p->gte;                          /* she copied from the GTE */
                p->peeked = 1;
                break;
            }
            if (!p->defined || p->cirno != p->truth)
                break;
            p->peeked = 0;
        }
    if (p->defined && p->cirno == p->truth)
        p->peeked = 0;
    k = (p->defined && p->cirno == p->truth) + 2 * (p->defined && p->gte == p->truth);
    p->key = k == 3 ? W_BOTH : k == 1 ? W_CIRNO : k == 2 ? W_GTE : W_NEITHER;
}

static void log_problem(int n, PROBLEM *p)
{
    char s[40];

    problem_text(s, p);
    printf("math %d: %s: truth %s%d, gte %d (out %08x %08x, flag %08x), cirno %d%s\n", n + 1, s,
           p->defined ? "" : "undefined ", p->truth, p->gte, p->raw[0], p->raw[1], p->raw[2], p->cirno,
           p->peeked ? " (peeked)" : "");
}

/* the GTE shows its work: two lines */
static void work_text(PROBLEM *p, char *l1, char *l2)
{
    char *d;

    switch (p->type) {
    case T_ADD:
        cat(l1, "MVMVA: identity rotation, plus TR");
        d = cat_int(cat(l2, "MAC1 = "), p->raw[1]);
        cat_int(cat(d, "   IR1 = "), p->gte);
        break;
    case T_MUL:
        cat(l1, "GPF: IR0 x IR1, IR1 holds 16 bits");
        d = cat_int(cat(l2, "MAC1 = "), p->raw[1]);
        cat_int(cat(d, "   IR1 = "), p->gte);
        break;
    case T_SQR:
        cat(l1, "SQR: IR1 x IR1, IR1 holds 0..32767");
        d = cat_int(cat(l2, "MAC1 = "), p->raw[1]);
        cat_int(cat(d, "   IR1 = "), p->gte);
        break;
    case T_AVG:
        cat(l1, "AVSZ3: sum x 0x555, a hair under 1/3");
        d = cat_int(cat(l2, "MAC0 = "), p->raw[1]);
        cat_int(cat(d, "   OTZ = MAC0>>12 = "), p->gte);
        break;
    default:
        cat(l1, p->b ? "RTPS: IR1 x (H/SZ3), 17-bit reciprocal" : "RTPS: H/0 is 0x1FFFF, not an error");
        d = cat_int(cat(l2, "SZ3 = "), p->raw[1] & 0xFFFF);
        cat_int(cat(d, "   SX2 = "), p->gte);
        break;
    }
}

/* ----------------------------------------------------------------------------------- the exam */
static int exam_t[] = { T_ADD, T_ADD, T_ADD, T_ADD, T_ADD,
                        T_MUL, T_MUL, T_MUL, T_MUL, T_MUL,
                        T_SQR, T_SQR, T_SQR, T_SQR,
                        T_AVG, T_AVG, T_AVG, T_AVG,
                        T_DIV, T_DIV, T_DIV, T_DIV, T_DIV, T_DIV, T_DIV, T_DIV };
static int exam_a[] = { 1, 100, 30000, -30000, 32767,
                        12, 181, 200, -200, 255,
                        9, 181, 182, 255,
                        3, 1, 300, 3000,
                        9, 10, 100, 9, 2000, -9, 1, 1023 };
static int exam_b[] = { 1, 23, 30000, -30000, 1,
                        12, 181, 200, 200, 255,
                        0, 0, 0, 0,
                        3, 2, 300, 3000,
                        3, 3, 7, 0, 1, 3, 30000, 1 };
static int exam_c[] = { 0, 0, 0, 0, 0,  0, 0, 0, 0, 0,  0, 0, 0, 0,  3, 3, 300, 3000,  0, 0, 0, 0, 0, 0, 0, 0 };
#define NEXAM (sizeof exam_t / sizeof exam_t[0])
static int exam_out[NEXAM];
static unsigned exam_sum;

static void exam(void)
{
    int i, j, raw[3];
    PROBLEM p;
    char s[40];

    exam_sum = 0x811C9DC5;                                 /* FNV-1a over every register read */
    for (i = 0; i < NEXAM; i++) {
        p.type = exam_t[i];
        p.a = exam_a[i];
        p.b = exam_b[i];
        p.c = exam_c[i];
        exam_out[i] = run_gte(p.type, p.a, p.b, p.c, raw);
        for (j = 0; j < 3; j++) {
            exam_sum = (exam_sum ^ (raw[j] & 0xFFFF)) * 0x01000193;
            exam_sum = (exam_sum ^ ((unsigned)raw[j] >> 16)) * 0x01000193;
        }
        problem_text(s, &p);
        printf("gte exam %2d: %-20s = %6d   out %08x %08x  flag %08x\n", i + 1, s, exam_out[i], raw[0], raw[1],
               raw[2]);
    }
    printf("gte exam: %d cases, checksum %08x\n", NEXAM, exam_sum);
}

/* ---------------------------------------------------------------------------------- drawing */
static void board(void)
{
    int i;

    rect_vgrad(0, 0, SCREEN_W, SCREEN_H, RGB(60, 40, 30), RGB(30, 20, 16), BLEND_NONE);   /* classroom wall */
    rect(8, 8, SCREEN_W - 16, 150, RGB(110, 70, 35), BLEND_NONE);                        /* frame */
    rect_vgrad(12, 12, SCREEN_W - 24, 142, RGB(30, 62, 44), RGB(20, 46, 34), BLEND_NONE);
    for (i = 0; i < 6; i++)                                                              /* old chalk */
        rect(30 + i * 47, 30 + (i * 37) % 100, 20 + (i * 13) % 25, 1, RGB(14, 18, 16), BLEND_ADD);
    rect(8, 158, SCREEN_W - 16, 5, RGB(140, 95, 50), BLEND_NONE);                        /* chalk tray */
    rect(40, 155, 10, 3, RGB(240, 240, 230), BLEND_NONE);
    rect(58, 155, 8, 3, RGB(240, 200, 200), BLEND_NONE);
    rect_vgrad(0, 200, SCREEN_W, 40, RGB(90, 60, 40), RGB(60, 40, 28), BLEND_NONE);       /* floor */
}

static void chalk(int y, char *s, int scale, u32 c)
{
    text((SCREEN_W - text_width(s, scale)) / 2, y, s, scale, c, lerp_rgb(c, RGB(0, 0, 0), 50), BLEND_NONE);
}

static void bubble(int x, int y, int w, char *who, char *s, u32 c)
{
    rect(x, y, w, 26, RGB(245, 245, 250), BLEND_NONE);
    rect(x, y + 25, w, 1, RGB(150, 150, 170), BLEND_NONE);
    text(x + 4, y + 2, who, 1, RGB(110, 110, 140), RGB(90, 90, 120), BLEND_NONE);
    text(x + 4, y + 13, s, 1, c, lerp_rgb(c, RGB(0, 0, 0), 60), BLEND_NONE);
}

static void gte_chip(int x, int y)
{
    int i;

    for (i = 0; i < 6; i++) {
        rect(x + 4 + i * 7, y - 3, 3, 3, RGB(200, 200, 190), BLEND_NONE);
        rect(x + 4 + i * 7, y + 26, 3, 3, RGB(200, 200, 190), BLEND_NONE);
    }
    rect_vgrad(x, y, 46, 26, RGB(50, 50, 56), RGB(30, 30, 34), BLEND_NONE);
    text(x + 11, y + 9, "GTE", 1, RGB(220, 220, 230), RGB(160, 160, 170), BLEND_NONE);
    rect(x + 3, y + 3, 2, 2, RGB(90, 90, 100), BLEND_NONE);
}

/* ---------------------------------------------------------------------------------- the loop */
void mathclass(void)
{
    static char s1[48], s2[48], s3[48], s4[48];
    int n = 0, score = 0, state = 0, pick = -1, t = 0, i, y;
    unsigned pr;
    char *say;

    gte_on();
    make_problem(&q, 0);
    log_problem(0, &q);

    for (;;) {
        pad_poll();
        t++;
#ifdef MATH_TEST
        if (t % 50 == 25)
            pad_pressed |= state == 0 ? PAD_TRIANGLE : state == 3 && n == NQ ? PAD_SELECT : PAD_CROSS;
        if (state == 4 && t % 50 == 24) {
            printf("math test: done\n");
            pad_pressed |= PAD_CIRCLE;
        }
#endif
        pr = pad_pressed;
        if (state == 0) {                                   /* asking */
            pick = pr & PAD_CROSS ? W_CIRNO : pr & PAD_CIRCLE ? W_GTE : pr & PAD_TRIANGLE ? W_BOTH
                 : pr & PAD_SQUARE ? W_NEITHER : -1;
            if (pr & PAD_START)
                break;
            if (pr & PAD_SELECT) {
                exam();
                state = 4;
            } else if (pick >= 0) {
                score += pick == q.key;
                printf("math %d: you said %s, it was %s\n", n + 1, who_name[pick], who_name[q.key]);
                state = 1;
                t = 0;
            }
        } else if (state == 1) {                            /* the reveal */
            if (pr & (PAD_CROSS | PAD_CIRCLE)) {
                if (++n == NQ) {
                    state = 3;
                    printf("math: report card %d/%d\n", score, NQ);
                } else {
                    make_problem(&q, n);
                    log_problem(n, &q);
                    state = 0;
                }
                t = 0;
            }
        } else if (state == 3) {                            /* report card */
            if (pr & PAD_CROSS) {
                n = score = 0;
                make_problem(&q, 0);
                log_problem(0, &q);
                state = 0;
            } else if (pr & PAD_SELECT) {
                exam();
                state = 4;
            } else if (pr & (PAD_CIRCLE | PAD_START))
                break;
        } else if (state == 4) {                            /* the exam sheet */
            if (pr & (PAD_CIRCLE | PAD_CROSS | PAD_START))
                state = n == NQ ? 3 : 0;
        }

        frame_begin(0);
        board();
        if (state == 4) {
            chalk(16, "GTE exam", 2, RGB(240, 240, 230));
            for (i = 0; i < NEXAM; i++) {
                PROBLEM p;
                char *d;
                p.type = exam_t[i];
                p.a = exam_a[i];
                p.b = exam_b[i];
                p.c = exam_c[i];
                d = problem_text(s1, &p);
                cat_int(cat(d, " = "), exam_out[i]);
                y = 34 + (i % 13) * 9;
                text(i < 13 ? 18 : 164, y, s1, 1, RGB(225, 230, 220), RGB(170, 180, 170), BLEND_NONE);
            }
            cat_hex(cat(s2, "Checksum "), exam_sum);
            text(18, 176, s2, 1, RGB(255, 225, 150), RGB(220, 170, 90), BLEND_NONE);
            text(18, 190, "Every register is on the TTY. Run it on", 1, RGB(230, 220, 210), RGB(180, 170, 160),
                 BLEND_NONE);
            text(18, 201, "another console and compare checksums.", 1, RGB(230, 220, 210), RGB(180, 170, 160),
                 BLEND_NONE);
            text(18, 222, "\201 Back", 1, RGB(200, 200, 220), RGB(150, 150, 180), BLEND_NONE);
        } else if (state == 3) {
            chalk(22, "Report Card", 2, RGB(240, 240, 230));
            cat_int(cat(cat_int(cat(s1, "Score "), score), " / "), NQ);
            chalk(58, s1, 2, RGB(255, 230, 150));
            say = score == NQ ? "Perfect! Better than me. Wait, no."
                : score == 9 ? "\200 out of 10! The perfect score!"
                : score >= 6 ? "Not bad. For a frog."
                : "See me after class.";
            draw_cirno(52, 232, 1);
            bubble(76, 172, 228, "Cirno", say, RGB(40, 60, 160));
            chalk(100, "\201 Again   \202 Back   SELECT GTE exam", 1, RGB(210, 220, 210));
        } else {
            cat_int(cat(cat_int(cat(s1, "Problem "), n + 1), " of "), NQ);
            text(20, 16, s1, 1, RGB(200, 210, 200), RGB(150, 165, 150), BLEND_NONE);
            cat_int(cat(s2, "Score "), score);
            text(SCREEN_W - 20 - text_width(s2, 1), 16, s2, 1, RGB(200, 210, 200), RGB(150, 165, 150), BLEND_NONE);
            problem_text(s3, &q);
            chalk(42, s3, 2, RGB(245, 245, 235));
            draw_cirno(36, 232, state == 0 && (t & 32));
            if (q.cirno == 9 && !q.peeked)
                cat(s4, "\200!");
            else
                cat(cat_int(s4, q.cirno), "!");
            bubble(60, 172, 98, q.peeked && state == 1 ? "Cirno (peeked)" : "Cirno", s4, RGB(40, 60, 160));
            gte_chip(262, 176);
            cat_int(s4, q.gte);
            bubble(164, 172, 92, "GTE", s4, RGB(40, 40, 40));
            if (state == 0) {
                chalk(78, "Who is right?", 1, RGB(220, 225, 215));
                chalk(100, "\201 Cirno   \202 GTE", 1, RGB(230, 235, 225));
                chalk(114, "\207 Both    \206 Neither", 1, RGB(230, 235, 225));
                chalk(140, "SELECT GTE exam   START Leave", 1, RGB(150, 170, 150));
            } else {
                if (pick == q.key)
                    text_outline((SCREEN_W - text_width("Correct!", 2)) / 2, 68, "Correct!", 2,
                                 RGB(128, 128, 90), RGB(90, 128, 90), RGB(10, 30, 15), 2, t * 6);
                else {
                    cat(cat(s1, "No: it was "), who_name[q.key]);
                    chalk(70, s1, 1, RGB(255, 170, 160));
                }
                if (q.defined)
                    cat(cat_int(cat(s1, "The answer is "), q.truth), ".");
                else
                    cat(s1, "Dividing by zero has no answer.");
                chalk(88, s1, 1, RGB(240, 240, 230));
                work_text(&q, s2, s3);
                chalk(106, s2, 1, RGB(170, 210, 255));
                chalk(117, s3, 1, RGB(170, 210, 255));
                flag_text(s4, q.raw[2]);
                chalk(128, s4, 1, RGB(170, 210, 255));
                chalk(144, "\201 Next", 1, RGB(150, 170, 150));
            }
        }
        frame_end();
    }
}
