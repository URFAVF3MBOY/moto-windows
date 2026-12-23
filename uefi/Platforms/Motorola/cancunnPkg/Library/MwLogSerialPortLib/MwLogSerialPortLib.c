#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/SerialPortLib.h>
#include <Library/TimerLib.h>

#include "FrameBuffer.h"
#include "Font.h"

#ifndef MWLOG_ON_SCREEN
#define MWLOG_ON_SCREEN 0
#endif

#define MWLOG_BASE   0x23D000000ULL
#define MWLOG_SIZE   0x01000000ULL
#define MWLOG_DATA   (MWLOG_BASE + 0x1000)
#define MWLOG_CAP    (MWLOG_SIZE - 0x1000)
#define MWLOG_MAGIC  0x313030474F4C574DULL

typedef struct {
  UINT64 Magic;
  UINT64 Total;
} MWLOG_HEADER;

STATIC
VOID
MwLogWrite (
  IN CONST UINT8 *Buffer,
  IN UINTN        NumberOfBytes)
{
  volatile MWLOG_HEADER *Hdr  = (volatile MWLOG_HEADER *)(UINTN)MWLOG_BASE;
  volatile UINT8        *Data = (volatile UINT8 *)(UINTN)MWLOG_DATA;
  UINT64                 Pos;

  if (Hdr->Magic != MWLOG_MAGIC) {
    Hdr->Total = 0;
    Hdr->Magic = MWLOG_MAGIC;
  }

  Pos = Hdr->Total;
  for (UINTN i = 0; i < NumberOfBytes; i++) {
    Data[(Pos + i) % MWLOG_CAP] = Buffer[i];
  }
  Hdr->Total = Pos + NumberOfBytes;

  if ((Pos % MWLOG_CAP) + NumberOfBytes <= MWLOG_CAP) {
    WriteBackDataCacheRange ((VOID *)(UINTN)(MWLOG_DATA + (Pos % MWLOG_CAP)), NumberOfBytes);
  } else {
    WriteBackDataCacheRange ((VOID *)(UINTN)MWLOG_DATA, MWLOG_CAP);
  }
  WriteBackDataCacheRange ((VOID *)(UINTN)MWLOG_BASE, sizeof (MWLOG_HEADER));
}

inline
STATIC
UINT8*
DrawPixel (
  IN UINT8  *Pixels,
  IN UINT32  PixelColor,
  IN UINT32  FontScale)
{
  for (UINT8 i = 0; i < FontScale; i++) {
    UINT32 Color = PixelColor;

    for (UINT8 j = 0; j < FB_BPP; j++) {
      *Pixels++ = (UINT8)Color;

      Color >>= 8;
    }
  }

  return Pixels;
}

inline
STATIC
UINT8*
DrawRow (
  IN UINT8  *Pixels,
  IN UINT32  RowData,
  IN UINT32  FontScale,
  IN UINTN   Stride)
{
  for (UINT8 i = 0; i < FontScale; i++) {
    UINT32 Data = RowData;

    for (UINT8 j = 0; j < FONT_WIDTH; j++) {
      UINT32 PixelColor = (Data & 1) ? 0xFFFFFFFF : 0x00000000;
      
      Pixels = DrawPixel (Pixels, PixelColor, FontScale);

      Data >>= 1;
    }

    Pixels += Stride;
  }
  
  return Pixels;
}

VOID
DrawGlyph (
  IN UINT8  *Pixels,
  IN UINT64  Glyph,
  IN UINT32  FontScale)
{
  UINTN Stride = (FB_WIDTH - (FONT_WIDTH * FontScale)) * FB_BPP;

  UINT32 TopGlyph    = (UINT32)(Glyph >> 32);
  UINT32 BottomGlyph = (UINT32)Glyph;

  UINT32 RowData = TopGlyph;

  for (UINT8 Row = 0; Row < 12; Row++) {
    if (Row == 6) {
      RowData = BottomGlyph;
    }

    Pixels = DrawRow (Pixels, RowData, FontScale, Stride);

    RowData >>= FONT_WIDTH;
  }
}

VOID
AdvanceNewLine (
  IN EFI_PHYSICAL_ADDRESS       FbBase,
  IN UINT64                     FbLength,
  IN EFI_FRAME_BUFFER_POSITION *CurrentPosition,
  IN EFI_FRAME_BUFFER_POSITION  MaxPosition)
{
  MicroSecondDelay (FB_DELAY_US);

  CurrentPosition->XPos  = 0;
  CurrentPosition->YPos += 1;

  if (CurrentPosition->YPos >= MaxPosition.YPos) {
    ZeroMem ((VOID *)FbBase, FB_WIDTH * FB_HEIGHT * FB_BPP);

    CurrentPosition->XPos = 0;
    CurrentPosition->YPos = 0;
  }
}

UINT8
GetFontScale ()
{
  UINT32 ShorterDimension = (FB_WIDTH < FB_HEIGHT) ? FB_WIDTH : FB_HEIGHT;

  return (ShorterDimension < 426) ? 1 : (UINT8)(ShorterDimension / 426);
}

VOID
GetFbPositions (
  IN  EFI_PHYSICAL_ADDRESS        FbBase,
  IN  UINT64                      FbLength,
  IN  UINT8                       FontScale,
  OUT EFI_FRAME_BUFFER_POSITION **CurrentPosition,
  OUT EFI_FRAME_BUFFER_POSITION  *MaxPosition)
{
  EFI_FRAME_BUFFER_POSITION LocalMaxPosition;

  *CurrentPosition = (EFI_FRAME_BUFFER_POSITION *)(FbBase + FbLength - sizeof (EFI_FRAME_BUFFER_POSITION));

  LocalMaxPosition.XPos = FB_WIDTH  / ((FONT_WIDTH  + 1) * FontScale);
  LocalMaxPosition.YPos = FB_HEIGHT / ((FONT_HEIGHT - 4) * FontScale);

  *MaxPosition = LocalMaxPosition;
}

VOID
WriteFrameBuffer (
  IN EFI_PHYSICAL_ADDRESS FbBase,
  IN UINT64               FbLength,
  IN UINT8                Character)
{
  EFI_FRAME_BUFFER_POSITION *CurrentPosition;
  EFI_FRAME_BUFFER_POSITION  MaxPosition;
  UINT8                     *Pixels;

  STATIC CONST UINT64 GlyphFont[] = GLYPH_FONT;

  UINT8 GlyphFontScale = GetFontScale ();

  GetFbPositions (FbBase, FbLength, GlyphFontScale, &CurrentPosition, &MaxPosition);

  if (Character >= 127) {
    return;
  }

  if (Character < 32) {
    if (Character == '\n') {
      AdvanceNewLine (FbBase, FbLength, CurrentPosition, MaxPosition);
    } else if (Character == '\r') {
      CurrentPosition->XPos = 0;
    }

    return;
  }

  if (CurrentPosition->XPos == 0 && Character == ' ') {
    return;
  }

  UINT64 Glyph = GlyphFont[Character - 32];

  UINTN GlyphWidth  = (FONT_WIDTH  + 1) * GlyphFontScale;
  UINTN GlyphHeight = (FONT_HEIGHT - 4) * GlyphFontScale;

  Pixels  = (VOID *)FbBase;
  Pixels += (UINTN)CurrentPosition->YPos * GlyphHeight * (FB_WIDTH * FB_BPP);
  Pixels += (UINTN)CurrentPosition->XPos * GlyphWidth  * FB_BPP;

  DrawGlyph (Pixels, Glyph, GlyphFontScale);

  CurrentPosition->XPos++;

  if (CurrentPosition->XPos >= MaxPosition.XPos) {
    AdvanceNewLine (FbBase, FbLength, CurrentPosition, MaxPosition);
  }
}

EFI_STATUS
GetFrameBufferMemory (
  OUT EFI_PHYSICAL_ADDRESS *Base,
  OUT UINT64               *Length)
{
  EFI_MEMORY_REGION_DESCRIPTOR FbRegion;

  LocateMemoryRegionByName ("Display Reserved", &FbRegion);
  LocateMemoryRegionByName ("Display_Reserved", &FbRegion);
  if (!FbRegion.Address && !FbRegion.Length) {
    return EFI_NOT_FOUND;
  }

  *Base   = FbRegion.Address;
  *Length = FbRegion.Length;

  return EFI_SUCCESS;
}

UINTN
EFIAPI
SerialPortWrite (
  IN UINT8 *Buffer,
  IN UINTN  NumberOfBytes)
{
  EFI_STATUS           Status;
  EFI_PHYSICAL_ADDRESS FbBase;
  UINT64               FbLength;

  BOOLEAN InterruptState = ArmGetInterruptState ();

  if (InterruptState) {
    ArmDisableInterrupts ();
  }

  MwLogWrite (Buffer, NumberOfBytes);

#if !MWLOG_ON_SCREEN
  if (InterruptState) {
    ArmEnableInterrupts ();
  }
  return NumberOfBytes;
#endif

  Status = GetFrameBufferMemory (&FbBase, &FbLength);
  if (EFI_ERROR (Status)) {
    if (InterruptState) {
      ArmEnableInterrupts ();
    }
    return NumberOfBytes;
  }

  for (UINTN i = 0; i < NumberOfBytes; i++) {
    WriteFrameBuffer (FbBase, FbLength, *Buffer++);
  }

  if (InterruptState) {
    ArmEnableInterrupts ();
  }

  WriteBackInvalidateDataCacheRange ((VOID *)FbBase, FbLength);

  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortRead (
  OUT UINT8 *Buffer,
  IN  UINTN  NumberOfBytes)
{
  return 0;
}

BOOLEAN
EFIAPI
SerialPortPoll ()
{
  return FALSE;
}

EFI_STATUS
EFIAPI
SerialPortSetControl (IN UINT32 Control)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortGetControl (OUT UINT32 *Control)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortSetAttributes (
  IN OUT UINT64             *BaudRate,
  IN OUT UINT32             *ReceiveFifoDepth,
  IN OUT UINT32             *Timeout,
  IN OUT EFI_PARITY_TYPE    *Parity,
  IN OUT UINT8              *DataBits,
  IN OUT EFI_STOP_BITS_TYPE *StopBits)
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SerialPortInitialize ()
{
  return EFI_SUCCESS;
}
