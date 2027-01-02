#include "amd_internal.h"
#include <fs/vfs.h>
#include <shared/fcntl.h>
#include <shared/errno.h>
#include <kmsg.h>

/* A start that hangs the machine must not hang every later one: the file is
 * on the disk while the GPU is being started and goes away afterwards,
 * whatever the result was. One that is still there tells of a hang. */
static char directory[]="/config/amdgpu";
static char marker[]="/config/amdgpu/starting";

int amd_guard_begin(int force){
    int err=0;
    vfile_t *f=vfs_open_kernel(marker,O_RDONLY,&err);
    if(f){
        vfs_close(f);
        if(!force){
            printk(KERN_ERR "amdgpu: the last start did not finish, the GPU stays off "
                   "(amdgpu=force or removing %s tries again)\n",marker);
            return -1;
        }
    }
    (void)vfs_mkdir(directory,0755);
    f=vfs_open_kernel(marker,O_WRONLY|O_CREAT,&err);
    if(!f || vfs_fsync(f)<0){
        if(f)vfs_close(f);
        printk(KERN_ERR "amdgpu: cannot write %s, the GPU stays off\n",marker);
        return -1;
    }
    vfs_close(f);
    return 0;
}
void amd_guard_end(void){
    if(vfs_remove(marker,VFS_RM_FILE|VFS_RM_KERNEL)<0)
        printk(KERN_WARNING "amdgpu: cannot remove %s\n",marker);
    vfs_sync_all(VFS_SYNC_DATA);
}
