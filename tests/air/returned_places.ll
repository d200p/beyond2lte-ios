; SPDX-License-Identifier: MIT
; S10 port, round 180: written for this project. Pointers that a function returns inside a struct, and another hands on: into two buffers,
; one at a place that moves and by two ways, the other at a known one; and what is read through them in a third function.
; RESULT | 563a1e01 e2c6aa8e 3619fde3 c2a68a70 16fadec5 a2866a52 f6dabea7 82664a34 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS of n: a word of b1 (4n, and one more for an odd n) + 3 times word 9 of b2 + n
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%wrap = type { ptr addrspace(1) }
%places = type { %wrap, i32, [2 x ptr addrspace(1)] }

define internal fastcc %places @choose(ptr addrspace(1) %0, ptr addrspace(1) %1, i32 %2) noinline {
  %4 = getelementptr inbounds i32, ptr addrspace(1) %1, i64 9
  %5 = insertvalue %places poison, i32 %2, 1
  %6 = insertvalue %places %5, ptr addrspace(1) %4, 2, 1
  %7 = and i32 %2, 1
  %8 = icmp eq i32 %7, 0
  br i1 %8, label %9, label %11

9:
  %10 = insertvalue %places %6, ptr addrspace(1) %0, 0, 0
  ret %places %10

11:
  %12 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 1
  %13 = insertvalue %places %6, ptr addrspace(1) %12, 0, 0
  ret %places %13
}

define internal %places @hands_on(ptr addrspace(1) %0, ptr addrspace(1) %1, i32 %2) noinline {
  %4 = call fastcc %places @choose(ptr addrspace(1) %0, ptr addrspace(1) %1, i32 %2)
  %5 = extractvalue %places %4, 0
  %6 = extractvalue %wrap %5, 0
  %7 = extractvalue %places %4, 1
  %8 = extractvalue %places %4, 2, 1
  %9 = insertvalue %places poison, ptr addrspace(1) %6, 0, 0
  %10 = insertvalue %places %9, i32 %7, 1
  %11 = insertvalue %places %10, ptr addrspace(1) %8, 2, 1
  ret %places %11
}

define internal i32 @reads(ptr addrspace(1) %0, %wrap %1, i32 %2) noinline {
  %4 = extractvalue %wrap %1, 0
  %5 = load i32, ptr addrspace(1) %0, align 4
  %6 = load i32, ptr addrspace(1) %4, align 4
  %7 = mul i32 %6, 3
  %8 = add i32 %5, %7
  %9 = add i32 %8, %2
  ret i32 %9
}

define void @returned_places(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2) {
  br label %loop

loop:
  %n = phi i64 [ 0, %3 ], [ %more, %loop ]
  %i = trunc i64 %n to i32
  %at = shl i64 %n, 2
  %from = getelementptr inbounds i32, ptr addrspace(1) %1, i64 %at
  %p = call %places @hands_on(ptr addrspace(1) %from, ptr addrspace(1) %2, i32 %i)
  %first = extractvalue %places %p, 0, 0
  %second = extractvalue %places %p, 2, 1
  %wrapped = insertvalue %wrap undef, ptr addrspace(1) %second, 0
  %number = extractvalue %places %p, 1
  %x = call i32 @reads(ptr addrspace(1) %first, %wrap %wrapped, i32 %number)
  %to = getelementptr inbounds i32, ptr addrspace(1) %0, i64 %n
  store i32 %x, ptr addrspace(1) %to, align 4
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
!2 = !{ptr @returned_places, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
