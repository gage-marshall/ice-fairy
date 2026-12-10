/* Controller in port 1, read directly over SIO0 (no BIOS, no interrupts). Bits are 1 = pressed. */
#define PAD_SELECT   0x0001
#define PAD_L3       0x0002
#define PAD_R3       0x0004
#define PAD_START    0x0008
#define PAD_UP       0x0010
#define PAD_RIGHT    0x0020
#define PAD_DOWN     0x0040
#define PAD_LEFT     0x0080
#define PAD_L2       0x0100
#define PAD_R2       0x0200
#define PAD_L1       0x0400
#define PAD_R1       0x0800
#define PAD_TRIANGLE 0x1000
#define PAD_CIRCLE   0x2000
#define PAD_CROSS    0x4000
#define PAD_SQUARE   0x8000

void pad_init(void);
void pad_poll(void);            /* once a frame */
extern unsigned short pad_held, pad_pressed;    /* pressed: new this frame, plus auto-repeat for the d-pad */
extern int pad_present;
int pad_id(int port);                            /* port 0 or 1: the device ID byte, -1 none */
int mc_read(int port, int frame, unsigned char *buf);   /* 128 bytes: 0 ok, -1 no card, -2 bad read */
int mc_write(int port, int frame, unsigned char *buf);  /* 128 bytes: 0 ok, -1 no card, -2/-3 failed */
