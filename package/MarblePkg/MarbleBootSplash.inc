// SPDX-License-Identifier: BSD-2-Clause-Patent
// Graphics only. Leave timeout, USB diagnostics and boot selection untouched.
#include "../MarbleBootBar.h"
#include "MarbleLogo.inc"
STATIC VOID MarbleBootSplash(UINTN Stage)
{
  EFI_GUID Guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop=NULL;
  if (Stage<1 || Stage>4 || EFI_ERROR(gBS->LocateProtocol(&Guid,NULL,(VOID **)&Gop)) ||
      !Gop || !Gop->Blt || !Gop->Mode || !Gop->Mode->Info ||
      Gop->Mode->FrameBufferBase!=0xb8000000ULL || Gop->Mode->FrameBufferSize<4320u*2400u) return;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info=Gop->Mode->Info;
  if (Info->HorizontalResolution!=1080 || Info->VerticalResolution!=2400 ||
      Info->PixelsPerScanLine!=1080 || Info->PixelFormat!=PixelBlueGreenRedReserved8BitPerColor) return;
  volatile UINT32 *Fb=(VOID *)(UINTN)Gop->Mode->FrameBufferBase;
  volatile UINT32 *Bar=Fb+MARBLE_BAR_Y*1080u;
  if (Stage==1 || (Bar[5*1080+310]&0xffffffu)!=MARBLE_BAR_INK) {
    CONST UINTN Size=444;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL Background={0x0f,0x0c,0x0b,0};
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Logo=AllocatePool(Size*Size*sizeof(*Logo));
    if (Logo) {
      UniXNULogoRender(Logo,Size,Background);
      Gop->Blt(Gop,&Background,EfiBltVideoFill,0,0,0,0,1080,2400,0);
      Gop->Blt(Gop,Logo,EfiBltBufferToVideo,0,0,(1080-Size)/2,898,Size,Size,0);
      FreePool(Logo);
    }
  }
  marbleBootBar(Bar,(unsigned)Stage);
  for (UINTN I=0;I<12u*4320u;I+=64) {
    __asm__ volatile("dc cvac, %0" :: "r"((UINTN)Bar+I) : "memory");
  }
  __asm__ volatile("dsb sy" ::: "memory");
}
