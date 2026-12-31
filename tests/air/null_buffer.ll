; SPDX-License-Identifier: MIT
; S10 port, round 146: written for this project (no shader of Apple's is in it). Whether a buffer was bound, and whether two
; places in one buffer are the same place.
; RESULT | 221b140d 3e373029 5a534c45 766f6861 928b847d aea7a099 cac3bcb5 e6dfd8d1 | 00000002 00000004 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS two stores that do not fold: only the phone knows what is bound
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

define void @null_buffer(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1) {
  %3 = icmp eq ptr addrspace(1) %0, null
  %4 = select i1 %3, i32 1, i32 2
  store i32 %4, ptr addrspace(1) %1, align 4
  %5 = load i32, ptr addrspace(1) %1, align 4
  %6 = and i32 %5, 3
  %7 = zext i32 %6 to i64
  %8 = getelementptr inbounds i32, ptr addrspace(1) %1, i64 %7
  %9 = getelementptr inbounds i32, ptr addrspace(1) %1, i64 2
  %10 = icmp ne ptr addrspace(1) %8, %9
  %11 = select i1 %10, i32 3, i32 4
  %12 = getelementptr inbounds i32, ptr addrspace(1) %1, i64 1
  store i32 %11, ptr addrspace(1) %12, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @null_buffer, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"perhaps"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint4", !"air.arg_name", !"answer"}
