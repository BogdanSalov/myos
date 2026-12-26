/*
 * ext4: names. Every call here is one operation: all of it survives a crash or
 * nothing. The names are checked by the caller to be there or not (the VFS
 * looks them up first), "." and ".." never come.
 */

#include "ext4_int.h"

static int name_check(ext4_inode_t *dir, const char *name) {
    int len = (int) strlen(name);
    if(!e4_is(dir, E4_MODE_DIR))
        return -ENOTDIR;
    if(len == 0)
        return -EINVAL;
    if(len > EXT4_NAME_LEN)
        return -ENAMETOOLONG;
    return dir->d->flags & (E4_INLINE_DATA_FL | E4_ENCRYPT_FL) ? -EOPNOTSUPP : len;
}

// To change the directory
static int name_check_write(ext4_inode_t *dir, const char *name) {
    int len = name_check(dir, name);
    if(len < 0)
        return len;
    if(dir->d->flags & (E4_IMMUTABLE_FL | E4_APPEND_FL))
        return -EPERM;
    return dir->d->links == 0 ? -ENOENT : len;
}

int ext4_lookup(ext4_inode_t *dir, const char *name, uint32_t *ino) {
    e4_buf_t *b;
    uint32_t off, lblk;
    int len = name_check(dir, name);
    if(len < 0)
        return len;
    int r = e4_dir_find(dir, name, len, &b, &off, &lblk);
    if(r < 0)
        return r;
    *ino = ((e4_dirent_t *) (b->data + off))->inode;
    e4_bput(dir->fs, b);
    return 0;
}

static int check_absent(ext4_inode_t *dir, const char *name) {
    uint32_t ino;
    int r = ext4_lookup(dir, name, &ino);
    return r == 0 ? -EEXIST : r == -ENOENT ? 0 : r;
}

/**
 * A new inode with a name. target: of a symbolic link, else NULL
 */
static int make(ext4_inode_t *dir, const char *name, uint32_t mode, const char *target, uint32_t *ino) {
    ext4_fs_t *fs = dir->fs;
    ext4_inode_t *in = NULL;
    int is_dir = (mode & E4_MODE_FMT) == E4_MODE_DIR;
    int len = name_check_write(dir, name);
    if(len < 0)
        return len;
    int r = check_absent(dir, name);
    if(r < 0 || (r = e4_op_begin(fs, 4)) < 0)
        return r;
    if(is_dir && dir->d->links >= 65000 && !e4_rocompat(fs, E4_RO_DIR_NLINK))
        return e4_op_end(fs, -EMLINK);
    if((r = e4_inew(fs, dir, mode, &in)) < 0)
        return e4_op_end(fs, r);

    if(is_dir) {
        r = e4_dir_init(in, dir->ino);
    } else if(target) {
        size_t n = strlen(target);
        if(n < sizeof(in->d->block)) {
            // A short one is in the inode, instead of the extent tree
            memset(in->d->block, 0, sizeof(in->d->block));
            memcpy(in->d->block, target, n);
            in->d->flags &= ~E4_EXTENTS_FL;
        } else {
            e4_buf_t *b;
            uint64_t start;
            uint32_t got;
            e4_map_t m;
            r = e4_ext_map(in, 0, &m);
            if(r == 0)
                r = e4_alloc_blocks(fs, m.goal, 1, 1, &start, &got);
            if(r == 0) {
                // On the disk at once, like the contents of any file
                if((r = e4_ext_add(in, 0, 1, start)) == 0 && (r = e4_bzero(fs, start, &b)) == 0) {
                    e4_add_blocks(in, 1);
                    memcpy(b->data, target, n);
                    r = e4_dev_write(fs, start, 1, b->data);
                    e4_bput(fs, b);
                    e4_bforget(fs, start);
                }
            }
        }
        if(r == 0)
            e4_set_isize(in, n);
    }
    if(r == 0)
        r = e4_dir_add(dir, name, len, in);
    if(r == 0) {
        in->d->links = is_dir ? 2 : 1;
        if(is_dir)
            e4_link_inc(dir);
        e4_touch(dir, 1);
        *ino = in->ino;
    }
    // Also after a failure: the directory may have grown before it. An inode that
    // got no name has no links: its last put frees it, a crash before finds it
    // on the orphan list
    int s = r == 0 ? e4_store(in) : e4_orphan_add(in);
    int d = e4_store(dir);
    r = r < 0 ? r : s < 0 ? s : d;
    r = e4_op_end(fs, r);
    ext4_iput(in);
    return r;
}

int ext4_create(ext4_inode_t *dir, const char *name, uint32_t mode, uint32_t *ino) {
    return make(dir, name, mode, NULL, ino);
}

int ext4_symlink(ext4_inode_t *dir, const char *name, const char *target, uint32_t *ino) {
    size_t n = strlen(target);
    if(n == 0)
        return -ENOENT;
    if(n >= dir->fs->bs)
        return -ENAMETOOLONG;
    return make(dir, name, E4_MODE_LNK | 0777, target, ino);
}

int ext4_link(ext4_inode_t *dir, const char *name, ext4_inode_t *in) {
    ext4_fs_t *fs = dir->fs;
    int len = name_check_write(dir, name);
    if(len < 0)
        return len;
    if(e4_is(in, E4_MODE_DIR) || (in->d->flags & (E4_IMMUTABLE_FL | E4_APPEND_FL)))
        return -EPERM;
    if(in->d->links == 0)
        return -ENOENT;
    int r = check_absent(dir, name);
    if(r < 0 || (r = e4_op_begin(fs, 0)) < 0)
        return r;
    if((r = e4_link_inc(in)) == 0 && (r = e4_dir_add(dir, name, len, in)) < 0)
        e4_link_dec(in);
    if(r == 0) {
        e4_touch(in, 0);
        e4_touch(dir, 1);
        r = e4_store(in);
    }
    int d = e4_store(dir);
    return e4_op_end(fs, r < 0 ? r : d);
}

// One name of in is gone
static int drop_link(ext4_inode_t *in) {
    if(e4_is(in, E4_MODE_DIR)) {
        in->d->links = 0;
    } else {
        e4_link_dec(in);
    }
    e4_touch(in, 0);
    // Without names it goes with its last user (ext4_iput)
    return in->d->links == 0 ? e4_orphan_add(in) : e4_store(in);
}

static int may_remove(ext4_inode_t *in) {
    if(in->d->flags & (E4_IMMUTABLE_FL | E4_APPEND_FL))
        return -EPERM;
    if(!e4_is(in, E4_MODE_DIR))
        return 0;
    int r = e4_dir_empty(in);
    return r < 0 ? r : r ? 0 : -ENOTEMPTY;
}

int ext4_unlink(ext4_inode_t *dir, const char *name, ext4_inode_t *in) {
    ext4_fs_t *fs = dir->fs;
    int len = name_check_write(dir, name);
    if(len < 0)
        return len;
    int r = may_remove(in);
    if(r < 0 || (r = e4_op_begin(fs, 0)) < 0)
        return r;
    if((r = e4_dir_remove(dir, name, len)) == 0) {
        if(e4_is(in, E4_MODE_DIR))
            e4_link_dec(dir);       // its ".."
        e4_touch(dir, 1);
        r = e4_store(dir);
    }
    if(r == 0)
        r = drop_link(in);
    return e4_op_end(fs, r);
}

int ext4_rename(ext4_inode_t *dir, const char *name, ext4_inode_t *in,
                ext4_inode_t *ndir, const char *nname, ext4_inode_t *target) {
    ext4_fs_t *fs = dir->fs;
    int is_dir = e4_is(in, E4_MODE_DIR);
    int len = name_check_write(dir, name), nlen = name_check_write(ndir, nname);
    if(len < 0 || nlen < 0)
        return len < 0 ? len : nlen;
    if(in->d->flags & (E4_IMMUTABLE_FL | E4_APPEND_FL))
        return -EPERM;
    int r = target ? may_remove(target) : check_absent(ndir, nname);
    if(r < 0 || (r = e4_op_begin(fs, 0)) < 0)
        return r;
    int moves = is_dir && dir != ndir;
    if(moves && !target && ndir->d->links >= 65000 && !e4_rocompat(fs, E4_RO_DIR_NLINK))
        return e4_op_end(fs, -EMLINK);
    r = target ? e4_dir_replace(ndir, nname, nlen, in) : e4_dir_add(ndir, nname, nlen, in);
    if(r < 0) {
        // Nothing but the size of the directory can have changed
        int s = e4_store(ndir);
        return e4_op_end(fs, s < 0 ? s : r);
    }
    r = e4_dir_remove(dir, name, len);
    if(r == 0 && moves)
        r = e4_dir_set_parent(in, ndir->ino);
    if(r == 0) {
        if(moves) {
            e4_link_dec(dir);
            e4_link_inc(ndir);
        }
        if(target && is_dir)
            e4_link_dec(ndir);
        e4_touch(dir, 1);
        e4_touch(ndir, 1);
        e4_touch(in, 0);
        r = e4_store(in);
    }
    if(r == 0)
        r = e4_store(dir);
    if(r == 0)
        r = e4_store(ndir);
    if(r == 0 && target)
        r = drop_link(target);
    // Half a rename isn't one: with the new name but not the old gone the
    // transaction must not commit
    if(r < 0 && !fs->failed)
        r = e4_fail(fs, "inode %u: rename failed half way (error %d)", in->ino, -r);
    return e4_op_end(fs, r);
}
