#ifndef ZERO_TEXT_OFFSET
#define ZERO_TEXT_OFFSET 0
#endif

#ifndef LK_FDT_HANDOFF_BASE
#define LK_FDT_HANDOFF_BASE 0
#endif

#ifndef LK_FDT_HANDOFF_MAX_SIZE
#define LK_FDT_HANDOFF_MAX_SIZE 0x1FF000
#endif

_Head:
  adr   x1, _Payload    /* Set _Entry address */
  b     _Start          /* Jump to the real code */

#if REQUIRES_KERNEL_HEADER == 1
#if ZERO_TEXT_OFFSET == 1
_StackBase:
  .quad 0               /* Text Offset = 0 (required by MediaTek LK) */

_StackSize:
  .quad (FD_SIZE + 0x1000) /* Image Size */
  .quad 0x0A            /* Flags: LE, 4K pages, relocatable anywhere */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long 0               /* Reserved */
#else
_StackBase:
  .quad FD_BASE         /* Text Offset */

_StackSize:
  .quad FD_SIZE         /* Image Size */
  .quad 0               /* Flags */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long 0               /* Reserved */
#endif
#endif

_Start:
#if LK_FDT_HANDOFF_BASE != 0
  /*
   * Preserve stock MediaTek LK's live FDT (passed in x0) and entry EL
   * into the dedicated handoff buffer at LK_FDT_HANDOFF_BASE:
   *   +0x0000: Magic   ("CP11FDT\0" = 0x0054444631315043)
   *   +0x0008: OrigX0  (original x0 physical address from LK)
   *   +0x0010: EntryEl (CurrentEL >> 2)
   *   +0x0018: FdtSize (valid copied byte length, or 0 if no valid FDT)
   *   +0x1000: Verbatim copy of LK FDT blob
   */
  ldr   x9, _HandoffBase
  ldr   x10, _HandoffMagic
  str   x10, [x9, #0]
  str   x0,  [x9, #8]
  mrs   x11, CurrentEL
  lsr   x11, x11, #2
  str   x11, [x9, #16]
  str   xzr, [x9, #24]

  cbz   x0, _SkipFdtCopy
  /* Check big-endian FDT magic 0xD00DFEED (bytes D0 0D FE ED -> LE u32 0xEDFE0DD0) */
  ldr   w12, [x0, #0]
  ldr   w13, _FdtMagicLe
  cmp   w12, w13
  b.ne  _SkipFdtCopy

  /* Read big-endian totalsize at [x0 + 4] and byte-swap */
  ldr   w12, [x0, #4]
  rev   w12, w12
  cbz   w12, _SkipFdtCopy
  ldr   w13, _FdtMaxSize
  cmp   w12, w13
  b.hi  _SkipFdtCopy

  /* Store valid FDT size in handoff header */
  mov   w14, w12
  str   x14, [x9, #24]

  /* Copy FDT blob to LK_FDT_HANDOFF_BASE + 0x1000 (16-byte chunks, rounded up) */
  add   x15, x9, #0x1000
  mov   x16, x0
  add   x14, x14, #15
  and   x14, x14, #~15
_FdtCopyLoop:
  ldp   x2, x3, [x16], #16
  stp   x2, x3, [x15], #16
  subs  x14, x14, #16
  b.ne  _FdtCopyLoop

_SkipFdtCopy:
#endif

  mov   x4, x1
  ldr   x5, _TargetFdBase
  cmp   x4, x5
  b.eq  _Entry
  ldr   x6, _TargetFdSize

  /* Check for forward overlap (src < dst && src + size > dst) -> copy backwards */
  cmp   x4, x5
  b.hs  _CopyForward
  add   x7, x4, x6
  cmp   x7, x5
  b.ls  _CopyForward

  /* Backward copy loop */
  add   x4, x4, x6
  add   x8, x5, x6
_CopyBackwardLoop:
  ldp   x2, x3, [x4, #-16]!
  stp   x2, x3, [x8, #-16]!
  subs  x6, x6, #16
  b.ne  _CopyBackwardLoop
  b     _FlushAndEntry

_CopyForward:
  mov   x8, x5
_CopyForwardLoop:
  ldp   x2, x3, [x4], #16
  stp   x2, x3, [x8], #16
  subs  x6, x6, #16
  b.ne  _CopyForwardLoop

_FlushAndEntry:
  dsb   sy
  ic    iallu
  dsb   sy
  isb

_Entry:
  br    x5

_Dead:
  b     _Dead

  .align 3
_TargetFdBase:
  .quad FD_BASE
_TargetFdSize:
  .quad FD_SIZE
#if LK_FDT_HANDOFF_BASE != 0
_HandoffBase:
  .quad LK_FDT_HANDOFF_BASE
_HandoffMagic:
  .quad 0x0054444631315043
_FdtMagicLe:
  .long 0xEDFE0DD0
_FdtMaxSize:
  .long LK_FDT_HANDOFF_MAX_SIZE
#endif

.text
.align 4

_Payload:
