; SPDX-License-Identifier: MIT
; S10 port, round 177: written for this project. What a function returns in a struct inside a struct, and an array by itself: the first was
; read as nothing (the places of every particle that VFX draws), the second refused.
; RESULT | f2e4d6c8 2b1d0f00 63554738 9b8d7f70 00000018 a19385c4 cac3bcb5 e6dfd8d1 | 413a332c 5d564f48 79726b64 958e8780 b1aaa39c cdc6bfb8 e9e2dbd4 05fef7f0 | 6059524b 7c756e67 98918a83 b4ada69f d0c9c2bb ece5ded7 0801faf3 241d160f | 7f78716a 9b948d86 b7b0a9a2 d3ccc5be efe8e1da 0b04fdf6 27201912 433c352e
; EXPECTS the numbers of the second buffer, moved and added
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v29-apple-ios27.0.0"

%inner = type { [2 x <4 x i32>], i32 }
%outer = type { i32, %inner, [8 x i8] }

define internal fastcc %outer @nested(ptr addrspace(1) %0, i32 %1) noinline {
  %3 = load <4 x i32>, ptr addrspace(1) %0, align 16
  %4 = getelementptr inbounds <4 x i32>, ptr addrspace(1) %0, i64 1
  %5 = load <4 x i32>, ptr addrspace(1) %4, align 16
  %6 = insertvalue %outer undef, i32 %1, 0
  %7 = insertvalue %outer %6, <4 x i32> %3, 1, 0, 0
  %8 = insertvalue %outer %7, <4 x i32> %5, 1, 0, 1
  %9 = add i32 %1, 5
  %10 = insertvalue %outer %8, i32 %9, 1, 1
  ret %outer %10
}

define internal fastcc [3 x i32] @three(ptr addrspace(1) %0, i32 %1) noinline {
  %3 = icmp eq i32 %1, 0
  br i1 %3, label %4, label %5

4:
  br label %8

5:
  %6 = load i32, ptr addrspace(1) %0, align 4
  %7 = add i32 %6, %1
  br label %8

8:
  %9 = phi i32 [ 1, %4 ], [ %7, %5 ]
  %10 = insertvalue [3 x i32] undef, i32 %9, 0
  %11 = insertvalue [3 x i32] %10, i32 %1, 1
  %12 = insertvalue [3 x i32] %11, i32 77, 2
  ret [3 x i32] %12
}

define void @returned_nested(ptr addrspace(1) "air-buffer-no-alias" %0, ptr addrspace(1) "air-buffer-no-alias" %1, ptr addrspace(1) "air-buffer-no-alias" %2) {
  %4 = call fastcc %outer @nested(ptr addrspace(1) %1, i32 3)
  %5 = extractvalue %outer %4, 1, 0, 1
  %6 = extractvalue %outer %4, 1, 0, 0
  %7 = add <4 x i32> %5, %6
  store <4 x i32> %7, ptr addrspace(1) %0, align 16
  %8 = extractvalue %outer %4, 1, 1
  %9 = extractvalue %outer %4, 0
  %10 = mul i32 %8, %9
  %11 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 4
  store i32 %10, ptr addrspace(1) %11, align 4
  %12 = load i32, ptr addrspace(1) %1, align 4
  %13 = and i32 %12, 2
  %14 = call fastcc [3 x i32] @three(ptr addrspace(1) %2, i32 %12)
  %15 = extractvalue [3 x i32] %14, 0
  %16 = extractvalue [3 x i32] %14, 2
  %17 = add i32 %15, %16
  %18 = getelementptr inbounds i32, ptr addrspace(1) %0, i64 5
  store i32 %17, ptr addrspace(1) %18, align 4
  ret void
}

!air.version = !{!0}
!air.language_version = !{!1}
!air.kernel = !{!2}
!0 = !{i32 2, i32 9, i32 0}
!1 = !{!"Metal", i32 4, i32 0, i32 0}
!2 = !{ptr @returned_nested, !3, !4}
!3 = !{}
!4 = !{!5, !6, !7}
!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b0"}
!6 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b1"}
!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"b2"}
