/*
 * Window and Surface resource objects.
 *
 * These objects deliberately contain no compositor policy. A Surface is a
 * typed description of pixel storage backed by a VMO. A Window is a logical
 * resource which retains a reference to a Surface. Geometry, stacking,
 * focus, input routing and composition remain in the userspace compositor.
 */
#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/mutex.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <shared/errno.h>

typedef struct surface_object {
    kobject_t obj;
    kobject_t *vmo;
    uint32_t vmo_rights;
    uint32_t width, height, stride, format;
    uint64_t size;
} surface_object_t;

typedef struct window_object {
    kobject_t obj;
    mutex_t lock;
    surface_object_t *surface;
} window_object_t;

static void surface_destroy(kobject_t *o) {
    surface_object_t *s = (surface_object_t *) o;
    kobj_put(s->vmo);
    kfree(s);
}

static void surface_describe(kobject_t *o, kobj_desc_t *d) {
    surface_object_t *s = (surface_object_t *) o;
    d->peer = s->vmo->koid;
    snprintf(d->info, sizeof(d->info), "%ux%u stride=%u", s->width, s->height, s->stride);
}

static const kobject_ops_t surface_ops = {
    .name = "surface",
    .destroy = surface_destroy,
    .describe = surface_describe,
};

static void window_destroy(kobject_t *o) {
    window_object_t *w = (window_object_t *) o;
    kobj_put(&w->surface->obj);
    kfree(w);
}

static void window_describe(kobject_t *o, kobj_desc_t *d) {
    window_object_t *w = (window_object_t *) o;
    mutex_lock(&w->lock);
    d->peer = w->surface->obj.koid;
    mutex_unlock(&w->lock);
}

static const kobject_ops_t window_ops = {
    .name = "window",
    .destroy = window_destroy,
    .describe = window_describe,
};

uint64_t sys_surface_create(uint64_t vh, uint64_t width, uint64_t height,
                            uint64_t stride, uint64_t format) {
    if(width == 0 || height == 0 || width > H_SURFACE_MAX_WIDTH ||
       height > H_SURFACE_MAX_HEIGHT || format != H_SURFACE_FORMAT_XRGB8888 ||
       width > 0xFFFFFFFFULL / 4 || stride < width * 4 || stride > 0xFFFFFFFFULL ||
       height > (~0ULL) / stride)
        return (uint64_t) -EINVAL;

    kobject_t *vmo;
    uint32_t rights;
    int r = handle_get(get_cur_proc(), (int) vh, H_TYPE_VMO,
                       H_RIGHT_MAP | H_RIGHT_READ | H_RIGHT_WRITE, &vmo, &rights);
    if(r < 0)
        return (uint64_t) (int64_t) r;

    uint64_t size = stride * height;
    uint64_t vmo_size = vmo_object_size(vmo);
    if(vmo_size < size) {
        kobj_put(vmo);
        return (uint64_t) -EINVAL;
    }

    surface_object_t *s = kmalloc(sizeof(*s));
    if(s == NULL) {
        kobj_put(vmo);
        return (uint64_t) -ENOMEM;
    }
    memset(s, 0, sizeof(*s));
    s->vmo = vmo;                 // consumes the reference returned by handle_get
    s->vmo_rights = rights;
    s->width = (uint32_t) width;
    s->height = (uint32_t) height;
    s->stride = (uint32_t) stride;
    s->format = (uint32_t) format;
    s->size = size;
    kobj_init(&s->obj, H_TYPE_SURFACE, &surface_ops, 0);
    int h = handle_create(get_cur_proc(), &s->obj, H_RIGHTS_SURFACE);
    kobj_put(&s->obj);
    return (uint64_t) (int64_t) h;
}

static int get_surface(uint64_t h, uint32_t need, surface_object_t **out) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_SURFACE, need, &o, NULL);
    if(r == 0)
        *out = (surface_object_t *) o;
    return r;
}

uint64_t sys_surface_get_vmo(uint64_t sh, uint64_t want) {
    surface_object_t *s;
    uint32_t surface_rights = 0;
    kobject_t *obj;
    int r = handle_get(get_cur_proc(), (int) sh, H_TYPE_SURFACE, H_RIGHT_READ, &obj, &surface_rights);
    s = r == 0 ? (surface_object_t *) obj : NULL;
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint32_t allowed = surface_rights & s->vmo_rights;
    uint32_t rights = (uint32_t) want;
    if(rights == H_RIGHT_SAME_RIGHTS)
        rights = allowed;
    else if(rights & ~allowed)
        r = -EACCES;
    if(r == 0)
        r = handle_create(get_cur_proc(), s->vmo, rights);
    kobj_put(&s->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_surface_info(uint64_t sh, uint64_t out) {
    surface_object_t *s;
    int r = get_surface(sh, H_RIGHT_READ, &s);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    if(!vmm_user_ok(get_cur_proc()->pdir, out, sizeof(h_surface_info_t), 1)) {
        kobj_put(&s->obj);
        return (uint64_t) -EFAULT;
    }
    h_surface_info_t info = {
        .width = s->width,
        .height = s->height,
        .stride = s->stride,
        .format = s->format,
        .vmo_koid = s->vmo->koid,
        .size = s->size,
    };
    memcpy((void *) out, &info, sizeof(info));
    kobj_put(&s->obj);
    return 0;
}

uint64_t sys_window_create(uint64_t sh) {
    surface_object_t *s;
    int r = get_surface(sh, H_RIGHT_READ, &s);
    if(r < 0)
        return (uint64_t) (int64_t) r;

    window_object_t *w = kmalloc(sizeof(*w));
    if(w == NULL) {
        kobj_put(&s->obj);
        return (uint64_t) -ENOMEM;
    }
    memset(w, 0, sizeof(*w));
    w->surface = s;               // consumes the reference returned by get_surface
    w->lock = (mutex_t) MUTEX_INIT;
    kobj_init(&w->obj, H_TYPE_WINDOW, &window_ops, 0);
    int h = handle_create(get_cur_proc(), &w->obj, H_RIGHTS_WINDOW);
    kobj_put(&w->obj);
    return (uint64_t) (int64_t) h;
}

uint64_t sys_window_set_surface(uint64_t wh, uint64_t sh) {
    kobject_t *wo;
    int r = handle_get(get_cur_proc(), (int) wh, H_TYPE_WINDOW, H_RIGHT_WRITE, &wo, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    surface_object_t *s;
    r = get_surface(sh, H_RIGHT_READ, &s);
    if(r < 0) {
        kobj_put(wo);
        return (uint64_t) (int64_t) r;
    }
    window_object_t *w = (window_object_t *) wo;
    mutex_lock(&w->lock);
    surface_object_t *old = w->surface;
    w->surface = s;
    mutex_unlock(&w->lock);
    kobj_put(&old->obj);
    kobj_put(wo);
    return 0;
}
