; SPDX-License-Identifier: MIT
; S10 port, round 179: written for this project. Two tables of constants in one shader, one of structs of twelve bytes, each read at a
; place known only when the shader runs: with one struct less than the number says, and in the other's middle.
; RESULT | 00020002 00000088 00060006 00002134 000007e2 fffffff0 000017a6 fffffc18 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS for each word of b1: the second number of struct ((w >> 4) & 3) + 1 - 1 of the first table times the short at (w >> 9) & 7 of the other
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%corner = type { i32, i32, i32 }

@corners = internal unnamed_addr addrspace(2) constant [5 x %corner] [%corner { i32 3, i32 17, i32 40 }, %corner { i32 5, i32 1009, i32 41 }, %corner { i32 7, i32 65537, i32 42 }, %corner { i32 11, i32 -2, i32 43 }, %corner { i32 13, i32 29, i32 44 }], align 4
@weights = internal unnamed_addr addrspace(2) constant [8 x i16] [i16 1, i16 2, i16 3, i16 500, i16 -7, i16 6, i16 77, i16 8], align 2

define void @two_tables(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1) {
  br label %loop

loop:
  %n = phi i64 [ 0, %2 ], [ %more, %loop ]
  %from = getelementptr inbounds i32, ptr addrspace(1) %1, i64 %n
  %w = load i32, ptr addrspace(1) %from, align 4
  %mid = lshr i32 %w, 4
  %low = and i32 %mid, 3
  %up = add nuw nsw i32 %low, 1
  %up64 = zext i32 %up to i64
  %a = getelementptr inbounds [5 x %corner], ptr addrspace(2) @corners, i64 0, i64 %up64, i32 1
  %b = getelementptr inbounds i8, ptr addrspace(2) %a, i64 -12
  %x = load i32, ptr addrspace(2) %b, align 4
  %high = lshr i32 %w, 9
  %k = and i32 %high, 7
  %k64 = zext i32 %k to i64
  %c = getelementptr inbounds [8 x i16], ptr addrspace(2) @weights, i64 0, i64 %k64
  %y = load i16, ptr addrspace(2) %c, align 2
  %z = sext i16 %y to i32
  %v = mul i32 %x, %z
  %to = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %n
  store i32 %v, ptr addrspace(1) %to, align 4
  %more = add i64 %n, 1
  %end = icmp eq i64 %more, 8
  br i1 %end, label %out, label %loop

out:
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @two_tables, !3, !4}
!3 = !{}
!4 = !{!5, !6}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
