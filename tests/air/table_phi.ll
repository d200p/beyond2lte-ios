; SPDX-License-Identifier: MIT
; S10 port, round 146: written for this project (no shader of Apple's is in it). One of two tables, chosen on a path, read at a
; computed place: the choice is a phi of constant expressions, the read a load_constant.
; RESULT | 221b140d 3e373029 5a534c45 766f6861 928b847d aea7a099 cac3bcb5 e6dfd8d1 | 00000042 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS 66
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

@one = internal unnamed_addr addrspace(2) constant [6 x i32] [i32 90, i32 91, i32 11, i32 22, i32 33, i32 44], align 4
@two = internal unnamed_addr addrspace(2) constant [6 x i32] [i32 80, i32 81, i32 55, i32 66, i32 77, i32 88], align 4

define void @table_phi(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1) {
  %3 = load i32, ptr addrspace(1) %0, align 4
  %4 = and i32 %3, 1
  %5 = icmp eq i32 %4, 0
  br i1 %5, label %6, label %7

6:
  br label %8

7:
  br label %8

8:
  %9 = phi ptr addrspace(2) [ getelementptr inbounds ([6 x i32], ptr addrspace(2) @one, i64 0, i64 2), %6 ], [ getelementptr inbounds ([6 x i32], ptr addrspace(2) @two, i64 0, i64 2), %7 ]
  %10 = and i32 %3, 3
  %11 = zext i32 %10 to i64
  %12 = getelementptr inbounds i32, ptr addrspace(2) %9, i64 %11
  %13 = load i32, ptr addrspace(2) %12, align 4
  store i32 %13, ptr addrspace(1) %1, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @table_phi, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"input"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"answer"}
