/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* QcaBluetooth firmware_get for wuji's WCN7860 (Peach/BRAHMA) Bluetooth: UniXNU-sheng package/BluetoothFirmware.c (639d6a0)
 * with the Peach names instead of WCN7850's hmtbtfw/hmtnv, and its strings in __DATA_CONST (the kernel's __TEXT is full).
 * Names, from the SM8850 Linux pin (Xlie-Electronic-Customs/linux 0eca928, kaanapali-oneplus-infiniti-common.dts
 * firmware-name = "brhbtnv20", "brhbtfw20.mbn"; btqca.c: the .tlv is the fallback rampatch):
 *   qca/brhbtfwXX.tlv | qca/brhbtfwXX.mbn          rampatch (the locked btqca.c reads a named rampatch as TLV)
 *   qca/brhbtnvXX.bin | qca/brhbtnvXX.bNN[NN]      NVM, board-id specific first (qca_get_nvm_name_by_board)
 * Read from /private/var/ngpu/firmware/qca/ (sheng's SHENG_BT_FIRMWARE_PREFIX "firmware/qca" under the Data addon), where the
 * lead stages the tablet's /vendor/bt_firmware/image files. Nothing is embedded. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <IOKit/IOLib.h>
#include "WujiBt.h"
#define QBT_FW_CONST __attribute__((section("__DATA_CONST,__const")))
extern volatile int native_gpu_addon_stage;   /* kern_exec.c: the addon's files are on the Data volume */
static bool hex_digit(char c) {return (c>='0' && c<='9') || (c>='a' && c<='f');}
static bool prefix(const char *s,const char *p,size_t n) {return !strncmp(s,p,n);}
static bool firmware_name(const char *name) {
    static const char qca[] QBT_FW_CONST="qca/",fw[] QBT_FW_CONST="brhbtfw",nv[] QBT_FW_CONST="brhbtnv";
    static const char tlv[] QBT_FW_CONST=".tlv",mbn[] QBT_FW_CONST=".mbn",bin[] QBT_FW_CONST=".bin";
    if(!name || !prefix(name,qca,4))return false;
    name+=4;
    if(strlen(name)==13 && prefix(name,fw,7) && hex_digit(name[7]) && hex_digit(name[8]) &&
        (!strcmp(name+9,tlv) || !strcmp(name+9,mbn)))return true;
    if(!prefix(name,nv,7) || strlen(name)<13 || !hex_digit(name[7]) || !hex_digit(name[8]))return false;
    if(!strcmp(name+9,bin))return true;
    if(name[9]!='.' || name[10]!='b')return false;
    size_t length=strlen(name+11);if(length<2 || length>4)return false;
    for(size_t i=11;name[i];i++)if(!hex_digit(name[i]))return false;
    return true;
}
int wuji_qcabt_firmware_wait(unsigned seconds) {
    for(unsigned s=0;native_gpu_addon_stage<1 && s<seconds;s++)IOSleep(1000);
    return native_gpu_addon_stage>=1?0:EAGAIN;
}
int wuji_qcabt_firmware_read(const char *name,uint8_t **data,size_t *size) {
    static const char format[] QBT_FW_CONST="/private/var/ngpu/firmware/qca/%s";
    if(!data || !size)return EINVAL;
    *data=NULL;*size=0;
    if(!firmware_name(name))return ENOENT;
    if(native_gpu_addon_stage<1)return EAGAIN;
    char path[96];snprintf(path,sizeof(path),format,name+4);
    vfs_context_t ctx=vfs_context_kernel();vnode_t vp=NULL;
    int error=vnode_open(path,FREAD,0,0,&vp,ctx);uint8_t *buffer=NULL;size_t length=0;
    if(!error) {
        struct vnode_attr va;VATTR_INIT(&va);VATTR_WANTED(&va,va_data_size);
        error=vnode_getattr(vp,&va,ctx);
        if(!error && (vnode_vtype(vp)!=VREG || !va.va_data_size || va.va_data_size>4u*1024*1024))error=EINVAL;
        if(!error) {
            length=(size_t)va.va_data_size;buffer=IOMallocData(length);
            if(!buffer)error=ENOMEM;
            else {
                int resid=0;
                error=vn_rdwr(UIO_READ,vp,(caddr_t)buffer,(int)length,0,UIO_SYSSPACE,IO_NOAUTH,
                    vfs_context_ucred(ctx),&resid,vfs_context_proc(ctx));
                if(!error && resid)error=EIO;
            }
        }
    }
    if(vp)vnode_close(vp,FREAD,ctx);
    if(error){if(buffer)IOFreeData(buffer,length);return error;}
    *data=buffer;*size=length;return 0;
}
void wuji_qcabt_firmware_release(uint8_t *data,size_t size) {if(data)IOFreeData(data,size);}
