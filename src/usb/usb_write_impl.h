// SPDX-License-Identifier: GPL-2.0-or-later
// Included only in the generated menu USB transport. Never compiled into kaiHEN.
#include "usb_output.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/iosupport.h>
#include <limits.h>

static int write_blocks(u32 lba, u32 count, const u8* data) {
    const u32 bs = g_info.block_size;
    if (!g_writable || !g_ready || g_write_failed || !bs || (u64)lba + count > g_info.block_count) return -1;
    while (count) {
        const u32 n = count < HS_PAGE / bs ? count : HS_PAGE / bs;
        const u32 bytes = n * bs, tag = g_tag++;
        u8 cbw[HS_CBW_LEN] = {0}, csw[HS_CSW_LEN];
        memcpy(cbw, "USBC", 4);memcpy(cbw+4,&tag,4);memcpy(cbw+8,&bytes,4);
        cbw[14]=10;cbw[15]=0x2a;wr32be(cbw+17,lba);cbw[22]=(u8)(n>>8);cbw[23]=(u8)n;
        // Do not retry a failed write: completion may be uncertain.
        if (hs_send(cbw,sizeof cbw) || hs_send(data,bytes) || hs_receive_csw(csw) ||
            rd32le(csw)!=CSW_SIGNATURE || rd32le(csw+4)!=tag || rd32le(csw+8)!=0 || csw[12]!=0) {
            fail("USB write failed (removed, protected or transport error)");return -1;
        }
        g_info.commands++;lba+=n;count-=n;data+=bytes;
    }
    return 0;
}
static int sync_drive(void) {
    if (!g_writable) return 0;
    if (!g_ready || g_write_failed) return -1;
    const u8 cdb[10] = {0x35};
    if (command(cdb,10,0,NULL)) {g_write_failed=true;fail("USB cache synchronization failed");return -1;}
    return 0;
}

static char output_root[160], output_path[176], output_final[80];
static unsigned output_files, output_dirs;
static bool output_active;

static int fat_errno(FRESULT fr) {
    switch(fr) {
    case FR_OK:return 0;
    case FR_NO_FILE:case FR_NO_PATH:return ENOENT;
    case FR_EXIST:return EEXIST;
    case FR_WRITE_PROTECTED:return EROFS;
    case FR_DENIED:return EACCES;
    case FR_INVALID_NAME:return EINVAL;
    case FR_NOT_ENOUGH_CORE:return ENOMEM;
    default:return EIO;
    }
}
static int output_error(struct _reent* r,FRESULT fr) {
    r->_errno=fat_errno(fr);return -1;
}
// Every operation is confined to the new staging subtree. Metadata queries can inspect its parents.
static const char* output_resolve(const char* path,bool mutation) {
    if(!output_active || !path || strncmp(path,"usbout:",7))return NULL;
    const char* p=path+7;
    if(strlen(p)>700 || strchr(p,'\\') || strchr(p,':'))return NULL;
    for(const char* c=p;*c;c++)if((unsigned char)*c<32)return NULL;
    for(const char* c=p;*c;) {
        while(*c=='/')c++;
        const size_t n=strcspn(c,"/");
        if((n==1&&c[0]=='.')||(n==2&&c[0]=='.'&&c[1]=='.'))return NULL;
        c+=n;
    }
    const size_t n=strlen(output_root);
    if(!strncmp(p,output_root,n) && (p[n]==0||p[n]=='/'))return p;
    if(!mutation && (!*p||!strcmp(p,"/")||!strcmp(p,"/n-launcher")))return p;
    return NULL;
}
static void output_stat(struct stat* st,FSIZE_t size,bool directory) {
    memset(st,0,sizeof *st);st->st_mode=(directory?S_IFDIR:S_IFREG)|0777;st->st_nlink=1;st->st_size=(off_t)size;
#ifndef _WIN32
    st->st_blksize=g_info.block_size;st->st_blocks=(size+511)/512;
#endif
}
static int output_open(struct _reent* r,void* file,const char* path,int flags,int mode) {
    (void)mode;const char* p=output_resolve(path,true);
    if(!p){r->_errno=EACCES;return -1;}
    BYTE access=(flags&O_ACCMODE)==O_RDONLY?FA_READ:(flags&O_ACCMODE)==O_WRONLY?FA_WRITE:FA_READ|FA_WRITE;
    if(flags&O_CREAT)access|=(flags&O_EXCL)?FA_CREATE_NEW:(flags&O_TRUNC)?FA_CREATE_ALWAYS:FA_OPEN_ALWAYS;
    mutexLock(&g_lock);
    FRESULT fr=g_write_failed?FR_DISK_ERR:f_open(file,p,access);
    if(fr==FR_OK && (flags&O_APPEND)) {
        fr=f_lseek(file,f_size((FIL*)file));
        if(fr!=FR_OK)f_close(file);
    }
    if(fr==FR_OK)output_files++;
    mutexUnlock(&g_lock);return fr==FR_OK?0:output_error(r,fr);
}
static int output_close(struct _reent* r,void* file) {
    mutexLock(&g_lock);FRESULT fr=f_close(file);if(output_files)output_files--;if(fr)g_write_failed=true;mutexUnlock(&g_lock);
    return fr==FR_OK?0:output_error(r,fr);
}
static ssize_t output_write(struct _reent* r,void* file,const char* data,size_t size) {
    mutexLock(&g_lock);UINT done=0;FRESULT fr=size>UINT_MAX?FR_INVALID_PARAMETER:g_write_failed?FR_DISK_ERR:f_write(file,data,(UINT)size,&done);
    if(fr!=FR_OK||done!=size)g_write_failed=true;
    mutexUnlock(&g_lock);if(fr!=FR_OK)return output_error(r,fr);if(done!=size){r->_errno=ENOSPC;return -1;}return (ssize_t)done;
}
static ssize_t output_read(struct _reent* r,void* file,char* data,size_t size) {
    mutexLock(&g_lock);UINT done=0;FRESULT fr=size>UINT_MAX?FR_INVALID_PARAMETER:f_read(file,data,(UINT)size,&done);mutexUnlock(&g_lock);
    return fr==FR_OK?(ssize_t)done:output_error(r,fr);
}
static off_t output_seek(struct _reent* r,void* file,off_t offset,int whence) {
    mutexLock(&g_lock);FIL* f=file;
    const uint64_t base=whence==SEEK_SET?0:whence==SEEK_CUR?f_tell(f):whence==SEEK_END?f_size(f):UINT64_MAX;
    if(base>INT64_MAX||(offset<0&&(uint64_t)(-(offset+1))+1>base)||(offset>0&&(uint64_t)offset>INT64_MAX-base)){
        mutexUnlock(&g_lock);r->_errno=EINVAL;return -1;
    }
    const uint64_t at=offset<0?base-((uint64_t)(-(offset+1))+1):base+(uint64_t)offset;
    const FRESULT fr=f_lseek(f,(FSIZE_t)at);const off_t pos=(off_t)f_tell(f);mutexUnlock(&g_lock);
    return fr==FR_OK?pos:output_error(r,fr);
}
static int output_fstat(struct _reent* r,void* file,struct stat* st) {
    (void)r;mutexLock(&g_lock);output_stat(st,f_size((FIL*)file),false);mutexUnlock(&g_lock);return 0;
}
static int output_getstat(struct _reent* r,const char* path,struct stat* st) {
    const char* p=output_resolve(path,false);if(!p){r->_errno=EACCES;return -1;}
    if(!*p||!strcmp(p,"/")){output_stat(st,0,true);return 0;}
    FILINFO info;mutexLock(&g_lock);FRESULT fr=f_stat(p,&info);if(fr==FR_OK)output_stat(st,info.fsize,(info.fattrib&AM_DIR)!=0);mutexUnlock(&g_lock);
    return fr==FR_OK?0:output_error(r,fr);
}
static int output_unlink(struct _reent* r,const char* path) {
    const char* p=output_resolve(path,true);if(!p){r->_errno=EACCES;return -1;}
    mutexLock(&g_lock);FRESULT fr=g_write_failed?FR_DISK_ERR:f_unlink(p);mutexUnlock(&g_lock);return fr==FR_OK?0:output_error(r,fr);
}
static int output_mkdir(struct _reent* r,const char* path,int mode) {
    (void)mode;const char* p=output_resolve(path,true);if(!p){r->_errno=EACCES;return -1;}
    mutexLock(&g_lock);FRESULT fr=g_write_failed?FR_DISK_ERR:f_mkdir(p);mutexUnlock(&g_lock);return fr==FR_OK?0:output_error(r,fr);
}
static DIR_ITER* output_diropen(struct _reent* r,DIR_ITER* it,const char* path) {
    const char* p=output_resolve(path,true);if(!p){r->_errno=EACCES;return NULL;}
    mutexLock(&g_lock);FRESULT fr=f_opendir(it->dirStruct,p);if(fr==FR_OK)output_dirs++;mutexUnlock(&g_lock);
    if(fr!=FR_OK){output_error(r,fr);return NULL;}return it;
}
static int output_dirnext(struct _reent* r,DIR_ITER* it,char* name,struct stat* st) {
    FILINFO info;mutexLock(&g_lock);FRESULT fr=f_readdir(it->dirStruct,&info);
    if(fr==FR_OK&&info.fname[0]){strcpy(name,info.fname);output_stat(st,info.fsize,(info.fattrib&AM_DIR)!=0);}mutexUnlock(&g_lock);
    if(fr!=FR_OK)return output_error(r,fr);if(!info.fname[0]){r->_errno=ENOENT;return -1;}return 0;
}
static int output_dirclose(struct _reent* r,DIR_ITER* it) {
    mutexLock(&g_lock);FRESULT fr=f_closedir(it->dirStruct);if(output_dirs)output_dirs--;mutexUnlock(&g_lock);return fr==FR_OK?0:output_error(r,fr);
}
static int output_space(struct _reent* r,const char* path,struct statvfs* st) {
    if(!output_resolve(path,false)){r->_errno=EACCES;return -1;}
    DWORD free_clusters;FATFS* fs;
    mutexLock(&g_lock);FRESULT fr=f_getfree("",&free_clusters,&fs);
    if(fr==FR_OK){memset(st,0,sizeof *st);st->f_bsize=st->f_frsize=g_info.block_size*fs->csize;st->f_blocks=fs->n_fatent-2;st->f_bfree=st->f_bavail=free_clusters;st->f_namemax=255;}
    mutexUnlock(&g_lock);return fr==FR_OK?0:output_error(r,fr);
}
static int output_fsync(struct _reent* r,void* file) {
    mutexLock(&g_lock);FRESULT fr=f_sync(file);if(fr)g_write_failed=true;mutexUnlock(&g_lock);return fr==FR_OK?0:output_error(r,fr);
}
static const devoptab_t output_device={
    .name="usbout",.structSize=sizeof(FIL),.open_r=output_open,.close_r=output_close,
    .write_r=output_write,.read_r=output_read,.seek_r=output_seek,.fstat_r=output_fstat,
    .stat_r=output_getstat,.unlink_r=output_unlink,.mkdir_r=output_mkdir,
    .dirStateSize=sizeof(DIR),.diropen_r=output_diropen,.dirnext_r=output_dirnext,.dirclose_r=output_dirclose,
    .statvfs_r=output_space,.fsync_r=output_fsync,.rmdir_r=output_unlink,.lstat_r=output_getstat
};
int usb_output_begin(const char* id,uint64_t nonce) {
    if(!id||strlen(id)!=16||output_active)return -1;
    for(unsigned i=0;i<16;i++)if(!((id[i]>='0'&&id[i]<='9')||(id[i]>='a'&&id[i]<='f')))return -1;
    snprintf(output_final,sizeof output_final,"/n-launcher/%s",id);
    snprintf(output_root,sizeof output_root,"/n-launcher/.extract-%s-%016llx",id,(unsigned long long)nonce);
    snprintf(output_path,sizeof output_path,"usbout:%s",output_root);
    mutexLock(&g_lock);int rc=-1;FILINFO st;
    if(!g_mounted||!g_ready||output_files||output_dirs)goto out;
    const FRESULT existing=f_stat(output_final,&st);
    if(existing!=FR_NO_FILE&&existing!=FR_NO_PATH){fail(existing==FR_OK?"USB destination already exists; nothing replaced":"USB destination cannot be checked");goto out;}
    g_writable=true;g_write_failed=false;
    FRESULT fr=f_mkdir("/n-launcher");if(fr!=FR_OK&&fr!=FR_EXIST)goto bad;
    fr=f_mkdir(output_root);if(fr!=FR_OK)goto bad;
    output_active=true;
    if(AddDevice(&output_device)<0){output_active=false;goto bad;}
    rc=0;goto out;
bad:
    fail("USB output cannot be created (protected, full or removed)");g_writable=false;
out:
    mutexUnlock(&g_lock);return rc;
}
const char* usb_output_stage(void){return output_path;}
int usb_output_is_exfat(void){return g_info.fs_type==FS_EXFAT;}
int usb_output_publish(void) {
    mutexLock(&g_lock);int rc=-1;FILINFO st;char marker[200];
    if(!output_active||output_files||output_dirs||g_write_failed)goto out;
    snprintf(marker,sizeof marker,"%s/info.txt",output_root);
    if(f_stat(marker,&st)!=FR_OK||!st.fsize||sync_drive())goto out;
    if(f_stat(output_final,&st)!=FR_NO_FILE)goto out;
    if(f_rename(output_root,output_final)!=FR_OK||sync_drive())goto out;
    rc=0;
out:
    if(rc)fail("USB output not confirmed; keep partial files and rescan before retrying");
    mutexUnlock(&g_lock);return rc;
}
int usb_output_end(void) {
    mutexLock(&g_lock);
    int rc=(g_write_failed||output_files||output_dirs)?-1:sync_drive();
    if(output_active){RemoveDevice("usbout:");output_active=false;}
    g_writable=false;mutexUnlock(&g_lock);return rc;
}
