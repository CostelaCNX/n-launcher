// SPDX-License-Identifier: GPL-2.0-or-later
// The real generated driver + real FatFs, on synthetic memory media and fake USB transfers.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iosupport.h>
#include "../build/usb/usb/usbms.c"

static unsigned char* media;
static const size_t media_size=96u<<20;
static const size_t volume_size=64u<<20;
static unsigned char in_data[65536];
static unsigned char current[31];
static u32 write_remaining,write_at;
static unsigned writes,syncs;
static int fail_after=-1;
static bool bad_csw,protected_media,bad_sync;
static const devoptab_t* device;
int AddDevice(const devoptab_t* d){device=d;return 3;}
int RemoveDevice(const char* name){assert(!strcmp(name,"usbout:"));device=NULL;return 0;}
void hs_set_log(UsbmsLog log){(void)log;}
void hs_logf(const char* fmt,...){(void)fmt;}
int hs_open(UsbmsOpenService open,u32 wait){(void)open;(void)wait;return 0;}
int hs_attach(u32 size,HsDrive* drive){(void)size;memset(drive,0,sizeof *drive);drive->in_mps=512;return 0;}
void hs_detach(void){}
void hs_close(void){write_remaining=0;}
int hs_changed(void){return 0;}
int hs_send(const void* ptr,u32 size){
    const u8* p=ptr;
    if(write_remaining){
        assert(size<=4096&&size<=write_remaining&&write_at+size<=media_size);
        if(fail_after==0)return -1;if(fail_after>0)fail_after--;
        if(!protected_media)memcpy(media+write_at,p,size);
        write_at+=size;write_remaining-=size;writes++;return 0;
    }
    assert(size==31&&!memcmp(p,"USBC",4));memcpy(current,p,31);
    if(p[15]==0x2a){
        assert(p[12]==0&&p[14]==10);write_remaining=rd32le(p+8);
        write_at=rd32be(p+17)*512;assert(write_remaining==(u32)((p[22]<<8)|p[23])*512);
    }
    if(p[15]==0x35)syncs++;
    return 0;
}
int hs_receive(u32 urb,u32 count,u32* got){
    const u32 n=urb*count;assert(n<=sizeof in_data);memset(in_data,0,n);
    if(current[15]==0x12)memcpy(in_data+8,"SYNTHETIC DRIVE",15);
    else if(current[15]==0x25){wr32be(in_data,(u32)(media_size/512-1));wr32be(in_data+4,512);}
    else if(current[15]==0x28){const u64 at=(u64)rd32be(current+17)*512;assert(at+n<=media_size);memcpy(in_data,media+at,n);}
    *got=n;return 0;
}
int hs_receive_csw(u8* out){
    memset(out,0,13);memcpy(out,"USBS",4);memcpy(out+4,current+4,4);
    if(bad_csw)out[4]^=1;
    if(protected_media&&current[15]==0x2a)out[12]=1;
    if(bad_sync&&current[15]==0x35)out[12]=1;
    return 0;
}
const u8* hs_in_data(void){return in_data;}
static void prepare_volume(bool exfat){
    assert(usbms_open(NULL,NULL,0)==0&&usbms_attach(4096,4)==0);
    g_writable=true;g_write_failed=false;g_volume_blocks=volume_size/512;
    u8 work[4096];MKFS_PARM param={0};param.fmt=(exfat?FM_EXFAT:FM_FAT32)|FM_SFD;param.au_size=512;
    assert(f_mkfs("",&param,work,sizeof work)==FR_OK);
    g_writable=false;assert(usbms_mount()==0);assert(usb_output_is_exfat()==(int)exfat);
}
static void put(const char* leaf,const char* data,size_t n){
    char path[256];snprintf(path,sizeof path,"%s/%s",usb_output_stage(),leaf);
    FIL file;struct _reent r={0};assert(device->open_r(&r,&file,path,O_CREAT|O_TRUNC|O_WRONLY,0)==0);
    assert(device->write_r(&r,&file,data,n)==(ssize_t)n);assert(device->fsync_r(&r,&file)==0);assert(device->close_r(&r,&file)==0);
}
static void run_volume(bool exfat){
    memset(media,0,media_size);prepare_volume(exfat);
    u8 bytes[512]={0};unsigned before=writes;assert(disk_write(0,bytes,10,1)==RES_WRPRT&&writes==before);
    assert(usb_output_begin("0100000000001000",1)==0);
    struct _reent r={0};FIL f;
    assert(device->open_r(&r,&f,"usbout:/outside",O_CREAT|O_WRONLY,0)==-1);
    char path[256];snprintf(path,sizeof path,"%s/../escape",usb_output_stage());assert(device->open_r(&r,&f,path,O_CREAT|O_WRONLY,0)==-1);
    snprintf(path,sizeof path,"%s/exefs",usb_output_stage());assert(device->mkdir_r(&r,path,0)==0);
    snprintf(path,sizeof path,"%s/held",usb_output_stage());assert(device->open_r(&r,&f,path,O_CREAT|O_WRONLY,0)==0);
    assert(usb_output_publish()==-1);assert(device->close_r(&r,&f)==0);
    char* large=malloc(200000);memset(large,'U',200000);put("exefs/main",large,200000);free(large);
    put("exefs/main.npdm","npdm",4);put("romfs.bin","romfs",5);put("info.txt","title_id=0100000000001000\n",26);
    struct statvfs sp;assert(device->statvfs_r(&r,usb_output_stage(),&sp)==0&&sp.f_bavail>0);
    assert(usb_output_publish()==0);assert(usb_output_end()==0);assert(!g_writable&&!device);
    FILINFO info;assert(f_stat("/n-launcher/0100000000001000/exefs/main",&info)==FR_OK&&info.fsize==200000);
    assert(usb_output_begin("0100000000001000",2)==-1&&!g_writable);
    assert(f_stat("/n-launcher/0100000000001000/exefs/main",&info)==FR_OK&&info.fsize==200000);
    assert(usb_output_begin("0100000000002000",3)==0);
    snprintf(path,sizeof path,"%s/info.txt",usb_output_stage());assert(device->open_r(&r,&f,path,O_CREAT|O_WRONLY,0)==0);
    fail_after=0;const ssize_t result=device->write_r(&r,&f,(const char*)bytes,sizeof bytes);
    const int closed=device->close_r(&r,&f);assert(result==-1||closed==-1);fail_after=-1;
    assert(usb_output_publish()==-1);assert(usb_output_end()==-1);
    usbms_close();assert(usbms_open(NULL,NULL,0)==0&&usbms_attach(4096,4)==0&&usbms_mount()==0);
    assert(f_stat("/n-launcher/0100000000002000",&info)==FR_NO_FILE);
    assert(f_stat("/n-launcher/0100000000001000/exefs/main",&info)==FR_OK&&info.fsize==200000);
    usbms_close();assert(syncs>0);
}
static void partition_volume(bool gpt) {
    memset(media,0,media_size);prepare_volume(false);usbms_close();
    const u32 start=2048,blocks=(u32)(volume_size/512);
    memmove(media+(size_t)start*512,media,volume_size);memset(media,0,(size_t)start*512);
    media[510]=0x55;media[511]=0xaa;u8* part=media+446;part[4]=gpt?0xee:0x0c;
    u32 value=gpt?1:start;memcpy(part+8,&value,4);value=gpt?(u32)(media_size/512-1):blocks;memcpy(part+12,&value,4);
    if(gpt){
        u8* header=media+512;memcpy(header,"EFI PART",8);u64 entries=2;memcpy(header+72,&entries,8);value=128;memcpy(header+80,&value,4);memcpy(header+84,&value,4);
        u8* entry=media+1024;entry[0]=1;u64 first=start,last=start+blocks-1;memcpy(entry+32,&first,8);memcpy(entry+40,&last,8);
    }
    const size_t sentinel=((size_t)start+blocks)*512;memset(media+sentinel,0x5a,512);
    assert(usbms_open(NULL,NULL,0)==0&&usbms_attach(4096,4)==0&&usbms_mount()==0);
    assert(g_info.partition_lba==start&&g_volume_blocks==blocks);
    assert(usb_output_begin("0100000000004000",7)==0);
    u8 data[512]={0};unsigned before=writes;
    assert(disk_write(0,data,blocks,1)==RES_PARERR&&writes==before);
    put("info.txt","metadata",8);assert(usb_output_publish()==0&&usb_output_end()==0);
    for(unsigned i=0;i<512;i++)assert(media[sentinel+i]==0x5a);
    usbms_close();
}
int main(void){
    media=malloc(media_size);assert(media);run_volume(false);run_volume(true);
    partition_volume(false);partition_volume(true);
    // A protected drive must reject the first metadata write, without publishing a destination.
    memset(media,0,media_size);prepare_volume(false);protected_media=true;
    assert(usb_output_begin("0100000000003000",4)==-1);protected_media=false;usb_output_end();usbms_close();
    memset(media,0,media_size);prepare_volume(true);bad_csw=true;assert(usb_output_begin("0100000000005000",8)==-1);bad_csw=false;usb_output_end();usbms_close();
    memset(media,0,media_size);prepare_volume(false);bad_sync=true;assert(usb_output_begin("0100000000006000",9)==-1);bad_sync=false;usb_output_end();usbms_close();
    memset(media,0,media_size);prepare_volume(false);assert(usb_output_begin("0100000000007000",10)==0);
    FIL full;struct _reent r={0};char path[256];snprintf(path,sizeof path,"%s/full.bin",usb_output_stage());
    assert(device->open_r(&r,&full,path,O_CREAT|O_WRONLY,0)==0);
    u8 chunk[65536]={0};bool filled=false;
    for(unsigned i=0;i<1100;i++)if(device->write_r(&r,&full,(const char*)chunk,sizeof chunk)<0){filled=true;break;}
    assert(filled&&g_write_failed);device->close_r(&r,&full);assert(usb_output_publish()==-1);usb_output_end();usbms_close();
    free(media);puts("PASS USB writer: FAT32/exFAT, MBR/GPT bounds, WRITE(10), sync, read-only gate, confined output, no overwrite, open handles, full drive, removal/protection/bad-CSW/sync failure");
}
