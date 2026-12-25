#!/usr/bin/env python3
"""Make, build and run PSX-PIO SDK apps (psx/apps/NAME -> build/psx/NAME.exe). docs/sdk.md has the tour.

  psxapp.py new NAME              a new app from the template: a GTE-lit spinning cube
  psxapp.py build NAME            build the SDK and the app (not the rest of psx/build.sh)
  psxapp.py run NAME [options]    build, stream it to the console through the board, show its printf
      --seconds S                 how long to show its output (default 3)
      --shot FILE.png             then halt it, save the screen, and let it carry on
      --serve                     stay attached until Ctrl-C: keep showing its output and serving its files
      --root DIR                  the files it sees through psx/sdk/host.h (default build/hostfs/NAME)

While attached, the app's host.h calls read and write files under its root; once this exits they return -1.

The link is PSX_LINK (default serial:auto; tcp:localhost:6698 for the PCSX-Redux shim). The psx MCP server
holds the board's serial port once it has been used: run apps through psx_run then, or reconnect it after.
"""
import os, re, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))

TEMPLATE = r'''/*
 * @NAME@: a PSX-PIO SDK app (tools/psxapp.py run @NAME@). Started from the template: a cube whose 24
 * vertices the GTE projects and lights every frame, a title, and the pad. docs/sdk.md has the tour.
 *
 * Pad: X changes the colour, up/down zoom.
 */
#include "psx.h"

#define S 300                       /* half the cube's edge */

static u32 v[24 * 2], nrm[24 * 2];   /* 6 faces x 4 corners: VXY(x, y) and z; normals the same, 4096 long */
static u32 sxy[24], sz[24], col[24];

/* each face: its normal, then two edges with u x v = normal, so its triangles face outward */
static int faces[6][9] = {
    {  1, 0, 0,   0, 1, 0,   0, 0, 1 }, { -1, 0, 0,   0, 0, 1,   0, 1, 0 },
    {  0, 1, 0,   0, 0, 1,   1, 0, 0 }, {  0,-1, 0,   1, 0, 0,   0, 0, 1 },
    {  0, 0, 1,   1, 0, 0,   0, 1, 0 }, {  0, 0,-1,   0, 1, 0,   1, 0, 0 },
};
static int corner[4][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };

/* two lights toward the upper left and the right (camera space), white and warm; a third off */
static int light_dir[9] = { -1800, -2400, -2700,   3500, 0, -2100,   0, 0, 0 };
static int light_col[9] = {  3000, 1900, 0,   3000, 1300, 0,   3200, 900, 0 };

static u32 colours[4] = { RGB(220, 230, 255), RGB(255, 170, 90), RGB(130, 255, 160), RGB(255, 120, 200) };

static void build_cube(void)
{
    int f, c, k, *a, p[3];

    for (f = 0; f < 6; f++) {
        a = faces[f];
        for (c = 0; c < 4; c++) {
            k = f * 4 + c;
            p[0] = (a[0] + a[3] * corner[c][0] + a[6] * corner[c][1]) * S;
            p[1] = (a[1] + a[4] * corner[c][0] + a[7] * corner[c][1]) * S;
            p[2] = (a[2] + a[5] * corner[c][0] + a[8] * corner[c][1]) * S;
            v[k * 2] = VXY(p[0], p[1]);
            v[k * 2 + 1] = p[2];
            nrm[k * 2] = VXY(a[0] * 4096, a[1] * 4096);
            nrm[k * 2 + 1] = a[2] * 4096;
        }
    }
}

static void face_tri(int a, int b, int c)
{
    u32 *p;

    if ((SX(sxy[b]) - SX(sxy[a])) * (SY(sxy[c]) - SY(sxy[a])) -
        (SY(sxy[b]) - SY(sxy[a])) * (SX(sxy[c]) - SX(sxy[a])) >= 0)
        return;                                     /* facing away */
    p = prim(6);
    if (!p)
        return;
    p[0] = col[a]; p[1] = sxy[a];
    p[2] = col[b]; p[3] = sxy[b];
    p[4] = col[c]; p[5] = sxy[c];
}

int main(void)
{
    int r[9], f, colour = 0, zoom = 2600;

    gpu_init();
    gpu_pipeline(1);                                /* the GPU draws one frame while we build the next */
    pad_init();
    gte_on();
    gte_set_screen(160 << 16, 120 << 16, 300);
    gte_set_bk(0x180, 0x180, 0x240);
    build_cube();
    printf("@NAME@: up\n");

    for (;;) {
        pad_poll();
        if (pad_pressed & PAD_CROSS)
            colour = (colour + 1) & 3;
        if (pad_held & PAD_UP && zoom > 1200)
            zoom -= 20;
        if (pad_held & PAD_DOWN && zoom < 6000)
            zoom += 20;

        mat_rotate(frame_count * 3, frame_count * 5, frame_count * 2, r);
        gte_matrix(r, 0, 0, zoom);
        gte_lights(light_dir, light_col, r);
        gte_rtpt(v, sxy, sz, 24);
        gte_ncct(nrm, col, 24, 0x30000000 | colours[colour]);   /* 0x30: gouraud triangle */

        frame_begin(RGB(10, 12, 30));
        rect_vgrad(0, 0, SCREEN_W, SCREEN_H, RGB(10, 14, 40), RGB(40, 16, 50), BLEND_NONE);
        for (f = 0; f < 24; f += 4) {               /* a convex shape: culling is all the sorting it needs */
            face_tri(f, f + 1, f + 2);
            face_tri(f + 1, f + 3, f + 2);
        }
        text_outline(12, 10, "@TITLE@", 2, RGB(255, 255, 255), RGB(160, 200, 255), RGB(10, 20, 60), 0, 0);
        text(12, SCREEN_H - 20, "X COLOUR   UP/DOWN ZOOM", 1, RGB(170, 180, 210), RGB(110, 120, 160), BLEND_NONE);
        frame_end();
    }
    return 0;
}
'''


def sh_build(name):
    cmd = f". psx/sdk/build.sh && mkdir -p $O $O/gen && sdk_build && app_build {name}"
    r = subprocess.run(["sh", "-c", cmd], cwd=ROOT, capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    if r.returncode:
        sys.exit(f"build failed:\n{out}")
    for line in out.splitlines():
        if line.startswith(f"build/psx/{name}.exe") or "rror" in line:
            print(line)
    return os.path.join(ROOT, "build", "psx", f"{name}.exe")


def cmd_new(name):
    if not re.fullmatch(r"[a-z][a-z0-9_]{0,23}", name):
        sys.exit("name: lowercase letters, digits and _, starting with a letter")
    d = os.path.join(ROOT, "psx", "apps", name)
    if os.path.exists(d):
        sys.exit(f"{d} exists")
    os.makedirs(d)
    with open(os.path.join(d, "main.c"), "w") as f:
        f.write(TEMPLATE.replace("@NAME@", name).replace("@TITLE@", name.upper().replace("_", " ")))
    print(f"psx/apps/{name}/main.c: the template. Run it: tools/psxapp.py run {name}")


def cmd_run(name, seconds, shot, serve=False, root=None):
    exe = sh_build(name)
    from psxpipe.host import Psx
    p = Psx(os.environ.get("PSX_LINK", "serial:auto"))
    p.connect()
    try:
        p.load_monitor()
        p.serve_files(root or os.path.join(ROOT, "build", "hostfs", name))
        t0 = time.time()
        p.run_exe(exe, settle=0.3)
        print(f"{name}: streamed and started in {time.time() - t0:.2f} s; files from {p.host_root}")
        end = time.time() + (1e9 if serve else seconds)
        try:
            while time.time() < end and not p.last_stop:
                time.sleep(0.25)
                out = p.read_tty()
                if out:
                    sys.stdout.write(out)
                    sys.stdout.flush()
        except KeyboardInterrupt:
            pass
        h = p.hostcalls
        if h["calls"]:
            print(f"host calls: {h['calls']} in {h['seconds']:.2f} s ({h['seconds'] / h['calls'] * 1000:.1f} ms each), "
                  f"{h['read']} bytes read, {h['written']} written, {h['errors']} returned -1")
        if p.last_stop:
            print(p.last_stop.describe())
        elif shot:
            p.halt()
            png = p.screenshot_png(0, 0, 320, 480)
            p.cont()
            with open(shot, "wb") as f:
                f.write(png)
            print(f"{shot}: both framebuffers (320x480)")
    finally:
        p.close()


def main():
    a = sys.argv[1:]
    if len(a) < 2 or a[0] not in ("new", "build", "run"):
        sys.exit(__doc__)
    if a[0] == "new":
        cmd_new(a[1])
    elif a[0] == "build":
        print(sh_build(a[1]))
    else:
        seconds = float(a[a.index("--seconds") + 1]) if "--seconds" in a else 3.0
        shot = a[a.index("--shot") + 1] if "--shot" in a else None
        root = a[a.index("--root") + 1] if "--root" in a else None
        cmd_run(a[1], seconds, shot, "--serve" in a, root)


if __name__ == "__main__":
    main()
