/*
 * Surface objects: a typed description (size, stride, format) of pixel storage
 * backed by a VMO, immutable once made. Windows, stacking, focus and
 * composition belong to the userspace compositor.
 */
#include <proc/kobject.h>
#include <proc/handle.h>
#include <proc/info.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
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

    // Whoever maps the surface (the compositor: every program's windows) must not
    // be the one that runs out of memory for its pages
    if((r = vmo_commit(vmo, size)) < 0) {
        kobj_put(vmo);
        return (uint64_t) (int64_t) r;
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

int surface_info(kobject_t *o, info_buf_t *b) {
    surface_object_t *s = (surface_object_t *) o;
    mx_surface_info_t *i = info_next(b);
    if(i) {
        i->width = s->width;
        i->height = s->height;
        i->stride = s->stride;
        i->format = s->format;
        i->vmo_koid = s->vmo->koid;
        i->size = s->size;
    }
    return 0;
}
