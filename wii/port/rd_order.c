/*
 * rd_order.c  The order the translucent list is drawn in, far to near, as the PowerVR2's per-pixel sort would give it.
 *
 * It sorts each triangle by the farthest-to-nearest 1/w it reaches on screen (its largest 1/w inside the frame), and keeps
 * layers that lie in one plane in the order sent, as the hardware does at one depth: the groups of a model (nl_obj.c,
 * patch 0066) that are planar and coplanar with each other (the select screen's plate and its text) share the
 * largest key of their triangles, so that float noise, and the slope of a tilted plane, can't put one before another.
 *
 * Checked offline on frames the Wii dumped (wii/tools/trans_order.py): about 6500 misordered pixels of 467000 in 27 frames,
 * against 62000 for the runs-of-depth rule it replaces.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "rd.h"
#include "rd_list.h"

#define SCREEN_W 640.0
#define SCREEN_H 480.0
#define EPS_FLAT 4e-6       /* of a 1/w: a sprite's layers are 1e-5 apart */
#define EPS_TILT 3e-4       /* a tilted plane's corners, as the model's float arithmetic leaves them */
#define PLANE_GROUP_MAX 32  /* a group of more triangles than this is a mesh, not a flat layer: no plane test */
#define NEIGHBOURS 24       /* a group is compared with this many after it: a model's layers are sent together */

static int valid_z(float z) {
    return z > 1e-12f && z < 1e12f;
}

/* the triangle's largest 1/w within the screen; 0 for none */
static float vis_max_z(const RD_TRI* t) {
    const RD_VTX* v = t->v;
    float zmax = 0.0f;
    int k, inside = 1;
    for (k = 0; k < 3; k++) {
        if (!valid_z(v[k].z)) {
            return 0.0f;
        }
        zmax = v[k].z > zmax ? v[k].z : zmax;
        if (!(v[k].x >= 0.0f && v[k].x <= (float)SCREEN_W && v[k].y >= 0.0f && v[k].y <= (float)SCREEN_H)) {
            inside = 0;
        }
    }
    if (inside) {
        return zmax;
    }
    for (k = 0; k < 3; k++) {       /* the nearest corner on the screen: that is the answer, with no polygon to clip */
        if (v[k].z == zmax && v[k].x >= 0.0f && v[k].x <= (float)SCREEN_W && v[k].y >= 0.0f && v[k].y <= (float)SCREEN_H) {
            return zmax;
        }
    }
    {
        double area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
        double zx, zy, px[10], py[10], qx[10], qy[10], best = 0.0;
        int n = 3, m, e, i;
        if (area == 0.0 || !(area == area)) {
            return zmax;
        }
        zx = (((double)v[1].z - v[0].z) * ((double)v[2].y - v[0].y) - ((double)v[2].z - v[0].z) * ((double)v[1].y - v[0].y)) / area;
        zy = (((double)v[2].z - v[0].z) * ((double)v[1].x - v[0].x) - ((double)v[1].z - v[0].z) * ((double)v[2].x - v[0].x)) / area;
        for (k = 0; k < 3; k++) {
            px[k] = v[k].x, py[k] = v[k].y;
        }
        /* Sutherland-Hodgman against the four edges of the screen */
        for (e = 0; e < 4; e++) {
            double lim = e == 0 ? 0.0 : e == 1 ? SCREEN_W : e == 2 ? 0.0 : SCREEN_H;
            m = 0;
            for (i = 0; i < n; i++) {
                int j = (i + 1) % n;
                double a = e < 2 ? px[i] : py[i], b = e < 2 ? px[j] : py[j];
                int ina = e == 0 || e == 2 ? a >= lim : a <= lim, inb = e == 0 || e == 2 ? b >= lim : b <= lim;
                if (ina != inb && m < 10) {
                    double s = (lim - a) / (b - a);
                    qx[m] = px[i] + (px[j] - px[i]) * s, qy[m] = py[i] + (py[j] - py[i]) * s;
                    m++;
                }
                if (inb && m < 10) {
                    qx[m] = px[j], qy[m] = py[j];
                    m++;
                }
            }
            n = m;
            memcpy(px, qx, sizeof(double) * (size_t)n), memcpy(py, qy, sizeof(double) * (size_t)n);
            if (n < 3) {
                return zmax;
            }
        }
        for (i = 0; i < n; i++) {
            double z = v[0].z + zx * (px[i] - v[0].x) + zy * (py[i] - v[0].y);
            best = z > best ? z : best;
        }
        return best > 0.0 ? (float)best : zmax;
    }
}

/* per triangle, worked out in the sort's one look at them, so that drawing needn't read the triangles again just to count them:
   1 usable and on screen (the float area is good enough), 2 flat in depth, 4 not one of those: the full test decides */
static uint16_t* ostate;
const uint16_t* rd_order_states(void) { return ostate; }       /* the state of the triangle at each place of the order */
static uint8_t* tflags;
static float* tarea;
const uint8_t* rd_order_flags(void) { return tflags; }
const float* rd_order_area(void) { return tarea; }

static void tri_info(const RD_TRI* t, int i) {
    const RD_VTX *a = &t->v[0], *b = &t->v[1], *c = &t->v[2];
    uint8_t f = 0;
    float area = 0.0f;
    if (fabsf(a->x) < 2048.0f && fabsf(b->x) < 2048.0f && fabsf(c->x) < 2048.0f && fabsf(a->y) < 2048.0f && fabsf(b->y) < 2048.0f &&
        fabsf(c->y) < 2048.0f && fabsf(a->u) < 1e7f && fabsf(b->u) < 1e7f && fabsf(c->u) < 1e7f && fabsf(a->v) < 1e7f &&
        fabsf(b->v) < 1e7f && fabsf(c->v) < 1e7f && valid_z(a->z) && valid_z(b->z) && valid_z(c->z)) {
        area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
        f = (area != 0.0f && area == area) ? 1 : 0;
        if (a->z == b->z && b->z == c->z) {
            f |= 2;
        }
    } else {
        f = 4;
    }
    tflags[i] = f, tarea[i] = area;
}

typedef struct {
    double zx, zy, c;       /* 1/w = zx * x + zy * y + c */
    int ref;                /* the triangle the plane was made from */
    uint8_t ok, flat;       /* ok: every triangle of the group lies in it */
    int cls;                /* union-find */
} GPLANE;

static int find(GPLANE* g, int a) {
    while (g[a].cls != a) {
        g[a].cls = g[g[a].cls].cls;
        a = g[a].cls;
    }
    return a;
}

/* the corners usable and the triangle not a line (what plane_of needs, without the plane) */
static int valid_tri(const RD_TRI* t) {
    const RD_VTX* v = t->v;
    int k;
    double area;
    for (k = 0; k < 3; k++) {
        if (!valid_z(v[k].z) || !(fabsf(v[k].x) < 1e6f && fabsf(v[k].y) < 1e6f)) {
            return 0;
        }
    }
    area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
    return area != 0.0 && area == area;
}

static int plane_of(const RD_TRI* t, GPLANE* p) {
    const RD_VTX* v = t->v;
    double area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
    int k;
    for (k = 0; k < 3; k++) {
        if (!valid_z(v[k].z) || !(fabsf(v[k].x) < 1e6f && fabsf(v[k].y) < 1e6f)) {
            return 0;
        }
    }
    if (area == 0.0 || !(area == area)) {
        return 0;
    }
    p->flat = v[0].z == v[1].z && v[1].z == v[2].z;
    p->zx = (((double)v[1].z - v[0].z) * ((double)v[2].y - v[0].y) - ((double)v[2].z - v[0].z) * ((double)v[1].y - v[0].y)) / area;
    p->zy = (((double)v[2].z - v[0].z) * ((double)v[1].x - v[0].x) - ((double)v[1].z - v[0].z) * ((double)v[2].x - v[0].x)) / area;
    p->c = v[0].z - p->zx * v[0].x - p->zy * v[0].y;
    return 1;
}

/* the triangle's corners within eps (of their 1/w) of the plane */
static int on_plane(const GPLANE* p, const RD_TRI* t, double eps) {
    int k;
    for (k = 0; k < 3; k++) {
        double z = t->v[k].z, d = p->zx * t->v[k].x + p->zy * t->v[k].y + p->c - z;
        if (!(fabs(d) <= eps * z)) {
            return 0;
        }
    }
    return 1;
}

/*
 * order[0..n) gets the triangle indices, far to near. gs[g] to ge[g] (exclusive) are the triangles of model group g.
 * Returns 0 if it had no memory (the caller draws in the order sent).
 */
int rd_order_trans(const RD_TRI* tris, int n, const int* gs, const int* ge, int ng, int* order, const RD_STATE* states, int nstates) {
    typedef struct { uint32_t k; int i; } KI;      /* a key and the triangle it belongs to travel together: the sort reads them in order */
    static KI *pa, *pb;
    static float* key;
    static int cap;
    static GPLANE* gp;
    static float* ckey;
    int i, g, h, pass;
    if (n <= 0) {
        return 1;
    }
    if (cap < n || pa == NULL) {
        int c = n > RD_MAX_TRIS ? n : RD_MAX_TRIS;
        free(pa), free(pb), free(key), free(gp), free(ckey), free(tflags), free(tarea), free(ostate);
        ostate = (uint16_t*)malloc(sizeof *ostate * (size_t)c);
        tflags = (uint8_t*)malloc((size_t)c);
        tarea = (float*)malloc(sizeof *tarea * (size_t)c);
        pa = (KI*)malloc(sizeof *pa * (size_t)c);
        pb = (KI*)malloc(sizeof *pb * (size_t)c);
        key = (float*)malloc(sizeof *key * (size_t)c);
        gp = (GPLANE*)malloc(sizeof *gp * 1024);
        ckey = (float*)malloc(sizeof *ckey * 1024);
        cap = c;
        if (pa == NULL || pb == NULL || key == NULL || gp == NULL || ckey == NULL || tflags == NULL || tarea == NULL || ostate == NULL) {
            free(pa), free(pb), free(key), free(gp), free(ckey), free(tflags), free(tarea), free(ostate);
            pa = NULL, pb = NULL, key = NULL, gp = NULL, ckey = NULL, tflags = NULL, tarea = NULL, ostate = NULL, cap = 0;
            return 0;
        }
    }
    for (i = 0; i < n; i++) {
        key[i] = vis_max_z(&tris[i]);
        tri_info(&tris[i], i);
    }
    if (ng > 1024) {
        ng = 1024;
    }
    /* each group's plane, if all its triangles share one */
    for (g = 0; g < ng; g++) {
        GPLANE* p = &gp[g];
        p->ok = 0, p->cls = g, p->ref = -1;
        ckey[g] = 0.0f;
        for (i = gs[g]; i < ge[g] && i < n; i++) {
            if (key[i] > ckey[g]) {
                ckey[g] = key[i];
            }
            if (p->ref < 0 && ge[g] - gs[g] <= PLANE_GROUP_MAX && plane_of(&tris[i], p)) {
                p->ref = i;
            }
        }
        if (p->ref >= 0 && ge[g] - gs[g] <= PLANE_GROUP_MAX) {
            double eps = p->flat ? EPS_FLAT : EPS_TILT;
            p->ok = 1;
            for (i = gs[g]; i < ge[g] && i < n; i++) {
                if (valid_tri(&tris[i]) && !on_plane(p, &tris[i], eps)) {
                    p->ok = 0;
                    break;
                }
            }
        }
    }
    /* planar groups lying in one plane are one layer */
    for (g = 0; g < ng; g++) {
        if (!gp[g].ok) {
            continue;
        }
        for (h = g + 1; h < ng && h <= g + NEIGHBOURS; h++) {
            double eps;
            if (!gp[h].ok || gp[h].flat != gp[g].flat) {
                continue;
            }
            eps = gp[g].flat ? EPS_FLAT : EPS_TILT;
            if (on_plane(&gp[g], &tris[gp[h].ref], eps) && on_plane(&gp[h], &tris[gp[g].ref], eps)) {
                gp[find(gp, h)].cls = find(gp, g);
            }
        }
    }
    {   /* a layer's key: the largest of its triangles' */
        for (g = 0; g < ng; g++) {
            if (gp[g].ok) {
                int r = find(gp, g);
                if (ckey[g] > ckey[r]) {
                    ckey[r] = ckey[g];
                }
            }
        }
        for (g = 0; g < ng; g++) {
            if (gp[g].ok) {
                float k = ckey[find(gp, g)];
                for (i = gs[g]; i < ge[g] && i < n; i++) {
                    key[i] = k;
                }
            }
        }
    }
    {   /* the menus' models (no view matrix) lie in tilted layers of one plane: a run of them is one layer, in the order sent */
        i = 0;
        while (i < n) {
            if (tris[i].state < nstates && states[tris[i].state].origin == RD_FRONT) {
                float m = 0.0f;
                int j = i, e;
                while (j < n && tris[j].state < nstates && states[tris[j].state].origin == RD_FRONT) {
                    m = key[j] > m ? key[j] : m;
                    j++;
                }
                for (e = i; e < j; e++) {
                    key[e] = m;
                }
                i = j;
            } else {
                i++;
            }
        }
    }
    for (i = 0; i < n; i++) {
        union { float f; uint32_t u; } k;
        k.f = key[i];
        pa[i].k = k.f > 0.0f && k.f < 3e38f ? k.u : 0;       /* a positive float's bits sort as the float */
        pa[i].i = i;
    }
    /* far to near, triangles of one key in the order sent: a stable radix sort, 11 bits a pass, the three counts in one look at the keys */
    {
        static unsigned hs[3][2048];
        KI *src = pa, *dst = pb;
        memset(hs, 0, sizeof hs);
        for (i = 0; i < n; i++) {
            uint32_t k = pa[i].k;
            hs[0][k & 2047]++, hs[1][k >> 11 & 2047]++, hs[2][k >> 22 & 2047]++;
        }
        for (pass = 0; pass < 3; pass++) {
            unsigned sum = 0, *h = hs[pass];
            int shift = pass * 11, skip = 0;
            for (i = 0; i < 2048; i++) {
                unsigned c = h[i];
                if (c == (unsigned)n) {
                    skip = 1;       /* every key has the same digit: the pass would change nothing */
                    break;
                }
                h[i] = sum;
                sum += c;
            }
            if (skip) {
                continue;
            }
            for (i = 0; i < n; i++) {
                dst[h[src[i].k >> shift & 2047]++] = src[i];
            }
            {
                KI* x = src;
                src = dst, dst = x;
            }
        }
        for (i = 0; i < n; i++) {
            order[i] = src[i].i;
            ostate[i] = tris[src[i].i].state;
        }
        return 1;
    }
}
